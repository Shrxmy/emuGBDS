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


bool Core::PrepareCpu() {
    bus_.set_attention(false);
    if (bus_.dma_ready()) {
        bus_.RunDma(); // the CPU waits while DMA has the bus
        bus_.set_attention(true);
        return false;
    }
    const bool halts_now = bus_.ConsumeHaltRequest();
    if (halts_now) {
        halted_ = true;
        stopped_ = bus_.stop_requested();
    }
    if (halted_) {
        bus_.set_attention(true);
        if (!WakeRequested()) {
            if (stopped_) {
                frame_ended_ = true; // the LCD, timers and sound stand still as well
            } else {
                bus_.Elapse(bus_.CyclesToNextEvent());
            }
            return false;
        }
        halted_ = false;
        stopped_ = false;
        bus_.Elapse(halts_now ? kNoHaltCycles : kWakeCycles);
    }
    if (bus_.interrupt_line()) {
        bus_.set_attention(true); // until it has been dealt with
        if ((cpu_.state().cpsr & arm::kCpsrIrqDisableBit) == 0u) {
            ServicePendingInterrupts();
        }
    }
    if (intr_wait_mask_ != 0u && !bus_.HasBios()) {
        bus_.set_attention(true);
        if (!IntrWaitFinished()) {
            halted_ = true;
            return false;
        }
    }
    if (bus_.dma_due()) {
        bus_.set_attention(true);
        cpu_.FetchAhead();
        bus_.Elapse(cpu_.TakeCycles(0u));
        return !bus_.dma_ready();
    }
    return true;
}


bool Core::RunFrame(std::string& error) {
    if (!initialized_ || !rom_loaded_) {
        error = "In-house GBA core is not initialized with a ROM";
        return false;
    }
    bus_.ResetRumbleLatch();

    bus_.apu().ClearSamples();
    bus_.PauseDma(false);
    cpu_.set_trace_frame(frame_counter_);
    frame_ended_ = false;
    const arm::CpuState& state = cpu_.state();
    while (!frame_ended_) {
        if (bus_.attention() && !PrepareCpu()) {
            continue;
        }
#ifndef NDEBUG
        const uint32_t pc_before = state.r[15];
        const uint32_t cpsr_before = state.cpsr;
#endif
        bus_.SetCpuInBios(state.r[15] < kBiosSize);
        if (!cpu_.StepPrefetchFast()) {
            error = cpu_.last_error();
            bus_.SyncTimers();
            return false;
        }
        bus_.Elapse(cpu_.TakeCycles(0u));
#ifndef NDEBUG
        if (!arm::IsOpenBusPc(pc_before) && arm::IsOpenBusPc(state.r[15])) {
            arm::ReportFirstPcEscape(frame_counter_, pc_before, state.r[15], 0u, cpsr_before, (cpsr_before & arm::kCpsrThumbBit) != 0u,
                bus_.Read32(kIrqCallbackAddress), bus_.Io16(kInterruptEnableAddress), bus_.Io16(kInterruptMasterEnableAddress),
                bus_.Io16(kInterruptFlagAddress));
        }
#endif
    }
    bus_.SyncTimers();
    if (stopped_) {
        bus_.apu().FillWithSilence(kCyclesPerFrame); // a key can end it before the next frame, which then finishes this picture
    }

    DumpVideoFrame();
    ++frame_counter_;
    if (bus_.rtc().ConsumeInterrupt()) {
        bus_.SetInterruptRequest(1u << 13u);
    }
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
    } else if ((backup.file().dirty() || bus_.rtc().changed()) && ++save_idle_frames_ >= kIdleFrames) {
        std::string error;
        if (!FlushSave(error)) {
            std::cerr << "[ingba] " << error << "\n";
            save_idle_frames_ = 0u; // retry after another quiet second
        }
    }
}


bool Core::FlushSave(std::string& error) {
    std::string clock_error;
    const bool saved = bus_.backup().Flush(error);
    const bool clock = bus_.rtc().Flush(clock_error);
    if (saved && !clock) {
        error = clock_error;
    }
    return saved && clock;
}


bool Core::Reset(std::string& error) {
    (void)error;
    saves_fit_ = true;
    bus_.UseBiosFile(true);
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
    drawn_x_ = 0u;
    layers_lately_ = 0u;
    vcount_matched_ = false;
    line_ = 0u;
    line_start_ = bus_.now();
    ScheduleLcd();
    bus_.ApplyKeyInputMasks(0u, 0x03FFu);
    bus_.Write16(kWaitCntAddress, 0u);
    bus_.SetPostFlg(bus_.HasBios() ? 0x00u : 0x01u);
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
    // The interrupt comes before the instruction at r15. The BIOS returns with `SUBS PC, LR, #4`, so LR is four bytes
    // past it, for both ARM and Thumb code.
    const uint32_t return_address = cpu_.state().r[15] + 4u;
    if (bus_.HasBios()) {
        if (bus_.Read8(kPostFlgAddress) == 0x00u) {
            return;
        }
#ifndef NDEBUG
        arm::ReportFirstBiosIrqEntry(frame_counter_, cpu_.state().r[15], return_address, bus_.PendingInterrupts(),
            bus_.Read32(kIrqCallbackAddress));
#endif
        cpu_.TakeInterrupt(0x00000018u, return_address);
        return;
    }

    const uint32_t callback = bus_.Read32(kIrqCallbackAddress);
    if (callback < 0x02000000u || callback >= 0x10000000u) {
        // No handler to run. Real hardware would crash here; reporting the interrupt keeps IntrWait going.
        const uint16_t flags = bus_.Read16(kBiosIrqFlagsAddress);
        bus_.Write16(kBiosIrqFlagsAddress, static_cast<uint16_t>(flags | bus_.PendingInterrupts()));
        return;
    }
    // The built-in BIOS (HleBiosImage) has the real one's IRQ entry and exit code.
    cpu_.TakeInterrupt(0x00000018u, return_address);
}


// Whether a BIOS function has begun and not returned, also while an interrupt handler of the game runs in between. The BIOS
// keeps its caller on the supervisor stack, which games leave alone. The way in and out of an interrupt does not count:
// it is the same code at the same place in every BIOS.
bool Core::InBiosCall() const noexcept {
    const arm::CpuState& state = cpu_.state();
    const uint32_t pc = state.r[15];
    const bool interrupt = pc == 0x18u || (pc >= 0x128u && pc < 0x140u);
    const uint32_t stack = (state.cpsr & arm::kCpuModeMask) == arm::kCpuModeSupervisor ? state.r[13] : state.banked_r13_r14_svc[0];
    return (pc < kBiosSize && !interrupt) || (stack >= 0x03007F00u && stack < 0x03007FE0u);
}


// States before version 11 do not say which BIOS they ran in. Only a BIOS function in progress needs to know.
void Core::ChooseBiosForOlderState(core::StateStream& s) {
    const bool in_call = InBiosCall();
    const bool built_in = intr_wait_mask_ != 0u || (in_call && bus_.RanBuiltInBios(cpu_.state().r[15]));
    if (in_call && !built_in && !bus_.HasBiosFile()) {
        s.Fail(kNeedsBiosFile);
        return;
    }
    bus_.UseBiosFile(!built_in);
}


void Core::SyncState(core::StateStream& s) {
    s.Tag("GBCR");
    cpu_.SyncState(s);
    bus_.SyncState(s, InBiosCall());
    s.Value(video_buffer_);
    if (s.version() < 7u) {
        s.Skip(kVideoHeight * 100u); // per-line register copies, which rendering line by line made unnecessary
    }
    s.Value(halted_);
    if (s.version() < 13u) {
        s.Skip(3u); // copies of DISPSTAT's flags
    } else {
        s.Value(vcount_matched_);
    }
    uint32_t frame_cycle = line_ * kCyclesPerScanline + static_cast<uint32_t>(bus_.now() - line_start_);
    s.Value(frame_cycle);
    s.Require(frame_cycle < kCyclesPerFrame);
    if (s.version() < 13u) {
        s.Skip(4u); // the same again
    }
    s.Value(frame_counter_);
    if (s.loading() && s.ok()) {
        RestoreLcd(frame_cycle, s.version() < 13u);
    }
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
    if (s.version() >= 13u) {
        s.Value(layers_lately_);
    } else {
        layers_lately_ = LayersOn() * 0x010101u;
        if (line_ == 0u && drawn_x_ == 0u && s.version() >= 7u) {
            ReloadAffineReferences(0x0Fu); // it used to happen when the first line was drawn
        }
    }
    if (s.version() < 11u && s.ok()) { // only when loading: new states are never this old
        if (s.version() < 7u) {
            intr_wait_mask_ = 0u; // 0.4.0 had none
        }
        ChooseBiosForOlderState(s);
    }
    if (s.version() < 7u && s.ok()) {
        UpgradeVersion6State();
    }
}


// v0.4.0 kept no internal reference points, and without a BIOS it left out some of the BIOS's register setup.
void Core::UpgradeVersion6State() noexcept {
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
    ReloadAffineReferences(0x0Fu);
    const int32_t line = static_cast<int32_t>(line_);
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
    return core::StateStream::Save([this](core::StateStream& s) { SyncState(s); }, out, saves_fit_);
}


bool Core::LoadState(const std::vector<uint8_t>& data, std::string& error) {
    if (!IsRunning()) {
        error = "No GBA game is running";
        return false;
    }
    // The state brings its own save chip and clock: what the game saved or set last must be in the files before it goes.
    Backup& backup = bus_.backup();
    if (!FlushSave(error)) {
        error = "the game's last save is not in its file yet and would be lost (" + error + ")";
        return false;
    }
    const std::vector<uint8_t> before = backup.data();
    if (!core::StateStream::Load([this](core::StateStream& s) { SyncState(s); }, data, error)) {
        return false;
    }
    saves_fit_ = core::StateStream::HasSaves(data);
    backup.StateLoaded(before, saves_fit_);
    return true;
}

} // namespace emugbds::ingba
