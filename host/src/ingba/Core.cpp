#include "emugbds/ingba/Core.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/arm/CpuConstants.h"
#include "emugbds/arm/DebugTrace.h"
#include "emugbds/ingba/MemoryConstants.h"
#include "emugbds/ingba/VideoConstants.h"

#include <algorithm>
#include <iostream>

namespace emugbds::ingba {

bool Core::Initialize(std::string& error) {
    (void)error;
    initialized_ = true;
    frame_counter_ = 0;
    last_unsupported_swi_ = 0u;
    halted_ = false;
    return Reset(error);
}


bool Core::LoadBios(const std::filesystem::path& bios_path, std::string& error) {
    return bus_.LoadBios(bios_path, error);
}


bool Core::LoadRom(const std::filesystem::path& rom_path, std::string& error) {
    if (!FlushSave(error) || !bus_.LoadRom(rom_path, error)) { // the old game's save is written first
        return false;
    }
    rom_loaded_ = true;
    if (!initialized_) {
        if (!Initialize(error)) {
            return false;
        }
    }
    return Reset(error);
}


// Runs one instruction, or takes the interrupt before it, unless the CPU is halted. Returns the
// cycles it took (1 while halted), or 0 when the CPU met something it cannot run.
EMUGBDS_ALWAYS_INLINE uint32_t Core::StepCpu(bool has_bios) {
    arm::CpuState& state = cpu_.state();
    if (halted_) {
        if (!WakeRequested()) {
            return 1u;
        }
        halted_ = false;
        stopped_ = false;
    }
#ifndef NDEBUG
    const uint32_t pre_step_pc = state.r[15];
    const uint32_t pre_step_instr = state.thumb
        ? static_cast<uint32_t>(bus_.Read16(pre_step_pc))
        : bus_.Read32(pre_step_pc);
    const uint32_t pre_step_cpsr = state.cpsr;
#endif
    if ((state.cpsr & arm::kCpsrIrqDisableBit) == 0u && bus_.PendingInterrupts() != 0u) {
        state.thumb = (state.cpsr & arm::kCpsrThumbBit) != 0u;
        ServicePendingInterrupts();
    }
    if (!has_bios && intr_wait_mask_ != 0u && !IntrWaitFinished()) {
        halted_ = true;
        return 1u;
    }
    bus_.SetCpuInBios(state.r[15] < kBiosSize);
    if (!cpu_.StepPrefetchFast()) {
        return 0u;
    }
    if (bus_.ConsumeHaltRequest()) {
        halted_ = true;
        stopped_ = bus_.stop_requested();
    }
#ifndef NDEBUG
    const uint32_t post_step_pc = state.r[15];
    if (!arm::IsOpenBusPc(pre_step_pc) && arm::IsOpenBusPc(post_step_pc)) {
        arm::ReportFirstPcEscape(
            frame_counter_,
            pre_step_pc,
            post_step_pc,
            pre_step_instr,
            pre_step_cpsr,
            (pre_step_cpsr & arm::kCpsrThumbBit) != 0u,
            bus_.Read32(kIrqCallbackAddress),
            bus_.Read16(kInterruptEnableAddress),
            bus_.Read16(kInterruptMasterEnableAddress),
            bus_.Read16(kInterruptFlagAddress));
    }
#endif
    return cpu_.TakeCycles();
}


bool Core::RunFrame(std::string& error) {
    if (!initialized_ || !rom_loaded_) {
        error = "In-house GBA core is not initialized with a ROM";
        return false;
    }

    uint32_t cycles = cycle_carry_;
    bus_.apu().ClearSamples();
    cpu_.set_trace_frame(frame_counter_);
    uint32_t lcd_cycle = lcd_cycle_in_frame_;
    uint32_t line_cycle = lcd_cycle % kCyclesPerScanline;
    uint32_t line_start = lcd_cycle - line_cycle;
    const bool has_bios = bus_.HasBios();

    // Cycles from here to the next H-Blank or line start.
    const auto to_lcd_edge = [&line_cycle] {
        return (line_cycle < kHBlankStartCycle ? kHBlankStartCycle : kCyclesPerScanline) - line_cycle;
    };
    while (cycles < kCyclesPerFrame) {
        uint32_t elapsed = 1u;
        if (bus_.dma_cycles() != 0u) {
            // The CPU waits while DMA has the bus; the LCD, timers and sound go on.
            elapsed = std::min({bus_.dma_cycles(), to_lcd_edge(), bus_.CyclesUntilTimerOverflow(), kCyclesPerFrame - cycles});
            bus_.ConsumeDmaCycles(elapsed);
        } else {
            elapsed = StepCpu(has_bios);
            if (elapsed == 0u) {
                error = cpu_.last_error();
                lcd_cycle_in_frame_ = lcd_cycle;
                bus_.FlushTimers();
                return false;
            }
            if (halted_ && !WakeRequested()) {
                // Nothing can wake the CPU before the next LCD edge or timer overflow.
                elapsed = std::min({to_lcd_edge(), bus_.CyclesUntilTimerOverflow(), kCyclesPerFrame - cycles});
            }
        }
        cycles += elapsed;
        bus_.AddTimerCycles(elapsed);
        const uint32_t prev_line_cycle = line_cycle;
        line_cycle += elapsed;
        lcd_cycle += elapsed;
        const bool lcd_written = bus_.ConsumeLcdWrite();
        const bool vcount_target_written = lcd_written && bus_.ConsumeVCountTargetWrite();
        if (lcd_written && prev_line_cycle < kHBlankStartCycle) {
            DrawBeforeWrite(line_start / kCyclesPerScanline, line_cycle);
        }
        if (line_cycle < kCyclesPerScanline) {
            if (line_cycle >= kHBlankStartCycle && prev_line_cycle < kHBlankStartCycle) {
                lcd_cycle_in_frame_ = lcd_cycle;
                AdvanceLcdTiming(line_start + kHBlankStartCycle);
            } else if (vcount_target_written) {
                lcd_cycle_in_frame_ = lcd_cycle;
                AdvanceLcdTiming(lcd_cycle);
            }
        } else {
            if (prev_line_cycle < kHBlankStartCycle) { // one long instruction ran over the whole H-Blank
                AdvanceLcdTiming(line_start + kHBlankStartCycle);
            }
            while (line_cycle >= kCyclesPerScanline) {
                line_cycle -= kCyclesPerScanline;
                line_start += kCyclesPerScanline;
                if (line_start >= kCyclesPerFrame) {
                    line_start -= kCyclesPerFrame;
                    lcd_cycle -= kCyclesPerFrame;
                }
            }
            lcd_cycle_in_frame_ = lcd_cycle;
            AdvanceLcdTiming(line_start);
            if (line_cycle >= kHBlankStartCycle) {
                AdvanceLcdTiming(line_start + kHBlankStartCycle);
            } else if (vcount_target_written) {
                AdvanceLcdTiming(lcd_cycle);
            }
        }
    }
    lcd_cycle_in_frame_ = lcd_cycle;
    bus_.FlushTimers();
    cycle_carry_ = cycles - kCyclesPerFrame; // the last step's overshoot belongs to the next frame

    DumpVideoFrame();
    ++frame_counter_;
    FlushSaveWhenIdle();
    return true;
}


void Core::FlushSaveWhenIdle() {
    // Save after the game has stopped writing for a second, so bursts of writes cost one file write.
    constexpr uint32_t kIdleFrames = 60u;
    const Backup& backup = bus_.backup();
    if (backup.file().revision() != save_revision_) {
        save_revision_ = backup.file().revision();
        save_idle_frames_ = 0u;
    } else if (backup.file().dirty() && ++save_idle_frames_ >= kIdleFrames) {
        std::string error;
        if (!FlushSave(error)) {
            std::cerr << "[ingba] " << error << "\n";
            save_idle_frames_ = 0u; // retry after another quiet second
        }
    }
}


bool Core::FlushSave(std::string& error) {
    return bus_.backup().Flush(error);
}


bool Core::Reset(std::string& error) {
    (void)error;
    cpu_.Reset();
    cpu_.state().thumb = false;
    if (bus_.HasBios()) {
        cpu_.state().cpsr = 0x000000D3u;
        cpu_.state().r[15] = kBiosBase;
        bus_.SetCpuInBios(true);
        bus_.SetBiosLatch(0u);
    } else {
        cpu_.state().cpsr = 0x0000001Fu;
        cpu_.state().r[13] = 0x03007F00u;
        cpu_.state().banked_r13_r14_usr[0] = 0x03007F00u;
        cpu_.state().banked_r13_r14_irq[0] = 0x03007FA0u;
        cpu_.state().banked_r13_r14_svc[0] = 0x03007FE0u;
        cpu_.state().r[15] = kRomBase;
        bus_.SetCpuInBios(false);
        bus_.SetBiosLatch(0xE129F000u);
        // What the BIOS leaves behind: unscaled affine backgrounds and a centred sound output.
        for (const uint32_t address : {0x04000020u, 0x04000026u, 0x04000030u, 0x04000036u}) {
            bus_.Write16(address, 0x0100u);
        }
        bus_.Write16(kSoundBiasAddress, 0x0200u);
    }
    intr_wait_mask_ = 0u;
    last_unsupported_swi_ = 0u;
    halted_ = false;
    stopped_ = false;
    bus_.ConsumeHaltRequest();
    bus_.ForgetVideoWrites();
    in_vblank_ = false;
    in_hblank_ = false;
    in_vcounter_match_ = false;
    drawn_x_ = 0u;
    lcd_cycle_in_frame_ = 0;
    cycle_carry_ = 0;
    bus_.ApplyKeyInputMasks(0u, 0x03FFu);
    bus_.Write16(kWaitCntAddress, 0x4317u);
    bus_.Write8(kPostFlgAddress, bus_.HasBios() ? 0x00u : 0x01u);
    bus_.SetLcdStatus(0u, false, false, true);
#ifndef NDEBUG
    arm::ResetPcDebugTrace();
#endif
    video_buffer_.fill(0xFF000000u);
    return true;
}


void Core::ApplyInputMasks(uint32_t press_mask, uint32_t release_mask) noexcept {
    bus_.ApplyKeyInputMasks(press_mask, release_mask);
}


uint16_t Core::dispcnt() const noexcept {
    return bus_.Read16(kDispCntAddress);
}


uint16_t Core::dispstat() const noexcept {
    return bus_.Read16(kDispStatAddress);
}


uint16_t Core::vcount() const noexcept {
    return bus_.Read16(kVCountAddress);
}


uint16_t Core::bgcnt(uint32_t index) const noexcept {
    if (index > 3u) {
        return 0u;
    }
    return bus_.Read16(kBgCntAddressBase + (index * 2u));
}


uint16_t Core::iflags() const noexcept {
    return bus_.Read16(kInterruptFlagAddress);
}


uint16_t Core::ie() const noexcept {
    return bus_.Read16(kInterruptEnableAddress);
}


uint16_t Core::ime() const noexcept {
    return bus_.Read16(kInterruptMasterEnableAddress);
}


uint64_t Core::dispcnt_write_count() const noexcept {
    return bus_.dispcnt_write_count();
}


uint16_t Core::last_dispcnt_written() const noexcept {
    return bus_.last_dispcnt_written();
}


void Core::ServicePendingInterrupts() noexcept {
    if ((cpu_.state().cpsr & arm::kCpsrIrqDisableBit) != 0u) {
        return;
    }

    const uint16_t pending = bus_.PendingInterrupts();
    if (pending == 0u) {
        return;
    }

    halted_ = false;
    if (bus_.HasBios()) {
        const uint8_t postflg = bus_.Read8(kPostFlgAddress);
        if (postflg == 0x00u) {
            return;
        }

        // The interrupt check runs before the instruction at r15 is
        // executed. The BIOS epilogue is `SUBS PC, LR, #4`, so LR must be
        // four bytes past that next instruction in this core's address
        // representation, for both ARM and Thumb execution.
        const uint32_t return_address = cpu_.state().r[15] + 4u;
#ifndef NDEBUG
        arm::ReportFirstBiosIrqEntry(
            frame_counter_,
            cpu_.state().r[15],
            return_address,
            pending,
            bus_.Read32(kIrqCallbackAddress));
#endif
        cpu_.EnterException(arm::kCpuModeIrq, 0x00000018u, false, return_address, true);
        return;
    }

    const uint32_t callback = bus_.Read32(kIrqCallbackAddress);
    if (callback < 0x02000000u || callback >= 0x10000000u) {
        // No handler to run. Real hardware would crash here; reporting the interrupt keeps IntrWait going.
        const uint16_t flags = bus_.Read16(kBiosIrqFlagsAddress);
        bus_.Write16(kBiosIrqFlagsAddress, static_cast<uint16_t>(flags | pending));
        return;
    }
    // The built-in BIOS (HleBiosImage) has the real one's IRQ entry and exit code.
    cpu_.EnterException(arm::kCpuModeIrq, 0x00000018u, false, cpu_.state().r[15] + 4u, true);
}


void Core::SyncState(core::StateStream& s) {
    s.Tag("GBCR");
    cpu_.SyncState(s);
    bus_.SyncState(s);
    s.Value(video_buffer_);
    if (s.version() < 7u) {
        s.Skip(kVideoHeight * 100u); // per-line register copies, which rendering line by line made unnecessary
    }
    s.Value(halted_);
    s.Value(in_vblank_);
    s.Value(in_hblank_);
    s.Value(in_vcounter_match_);
    s.Value(lcd_cycle_in_frame_);
    s.Require(lcd_cycle_in_frame_ < kCyclesPerFrame);
    s.Value(cycle_carry_);
    s.Value(frame_counter_);
    if (s.version() >= 7u) {
        s.Value(affine_x_);
        s.Value(affine_y_);
        s.Value(intr_wait_mask_);
        s.Value(intr_wait_pc_);
    }
    if (s.version() >= 8u) {
        s.Value(stopped_);
        s.Value(drawn_x_);
        s.Require(drawn_x_ < kVideoWidth);
        s.Value(pixel_x_);
        s.Value(pixel_y_);
    } else if (s.loading()) {
        stopped_ = false;
        drawn_x_ = 0u; // the older versions drew a line at its end, and their frames end near the start of one
    }
    if (s.version() < 7u && s.ok()) {
        UpgradeVersion6State();
    }
}


// v0.4.0 kept no internal reference points, and without a BIOS it left out some of the BIOS's register setup.
void Core::UpgradeVersion6State() noexcept {
    intr_wait_mask_ = 0u;
    cycle_carry_ = lcd_cycle_in_frame_; // its IntrWait could leave the picture out of step with RunFrame
    if (!bus_.HasBios()) {
        if ((bus_.Io16(kDispCntAddress) & kModeMask) >= 3u && bus_.Io32(kBg2AffineAddress) == 0u &&
            bus_.Io32(kBg2AffineAddress + 4u) == 0u) {
            bus_.Write16(kBg2AffineAddress, 0x0100u);
            bus_.Write16(kBg2AffineAddress + 6u, 0x0100u);
        }
        if (bus_.Io16(kSoundBiasAddress) == 0u) {
            bus_.Write16(kSoundBiasAddress, 0x0200u);
        }
    }
    ReloadAffineReferences(0x0Fu, bus_.video_registers());
    const int32_t line = static_cast<int32_t>(lcd_cycle_in_frame_ / kCyclesPerScanline);
    for (uint32_t i = 0u; line < static_cast<int32_t>(kVisibleScanlines) && i < 2u; ++i) {
        const uint32_t base = kBg2AffineAddress + i * 0x10u;
        affine_x_[i] += static_cast<int16_t>(bus_.Io16(base + 2u)) * line;
        affine_y_[i] += static_cast<int16_t>(bus_.Io16(base + 6u)) * line;
    }
}


bool Core::SaveState(std::vector<uint8_t>& out, std::string& error) {
    if (!IsRunning()) {
        error = "No GBA game is running";
        return false;
    }
    return core::StateStream::Save([this](core::StateStream& s) { SyncState(s); }, out);
}


bool Core::LoadState(const std::vector<uint8_t>& data, std::string& error) {
    if (!IsRunning()) {
        error = "No GBA game is running";
        return false;
    }
    return core::StateStream::Load([this](core::StateStream& s) { SyncState(s); }, data, error);
}

} // namespace emugbds::ingba
