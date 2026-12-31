#pragma once

// DS I/O ports shared by MemoryBus and the scheduler: per-CPU interrupt
// controllers, DISPSTAT/VCOUNT, DMA, timers, keypad, IPC, memory/power control,
// POSTFLG, and HALTCNT (whose GBA-mode setting hands the console to the GBA core).
// Registers are accessed per 32-bit word with a byte-lane mask; CPU index 0 is
// the ARM9 and 1 is the ARM7.

#include "emugbds/inds/GameCard.h"
#include "emugbds/inds/DsiAes.h"
#include "emugbds/inds/DsiCamera.h"
#include "emugbds/inds/DsiI2c.h"
#include "emugbds/inds/DsiSdMmc.h"
#include "emugbds/inds/DsiWifiSdio.h"
#include "emugbds/inds/Ipc.h"
#include "emugbds/inds/MathUnit.h"
#include "emugbds/inds/Rtc.h"
#include "emugbds/inds/Sound.h"
#include "emugbds/inds/Spi.h"
#include "emugbds/inds/Timers.h"
#include "emugbds/inds/Wifi.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::arm {
class ArmCpu;
}

namespace emugbds::inds {

class MemoryBus;

class Io {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    static constexpr uint32_t kIrqVBlank = 1u << 0;
    static constexpr uint32_t kIrqHBlank = 1u << 1;
    static constexpr uint32_t kIrqVCount = 1u << 2;
    static constexpr uint32_t kIrqSerial = 1u << 7; // ARM7: the SI line, which is the clock's /INT
    static constexpr uint32_t kIrqKeypad = 1u << 12;
    static constexpr uint32_t kIrqHinge = 1u << 22;
    static constexpr uint16_t kVisibleLines = 192u;
    static constexpr uint16_t kTotalLines = 263u;
    static constexpr uint16_t kRenderStartLine = 214u; // the 3D renderer starts on the next frame here

    explicit Io(MemoryBus& memory) noexcept : memory_(memory) {}
    Io(const Io&) = delete;
    Io& operator=(const Io&) = delete;

    void Reset(bool warm = false);
    bool dsi_reset_requested() const noexcept { return dsi_ && dsi_->i2c.reset_requested(); }
    uint8_t dsi_boot_flag() const noexcept { return dsi_ ? dsi_->i2c.boot_flag() : 0; }
    // Return false for registers that are not emulated yet.
    bool ReadWord(int cpu, uint32_t address, uint32_t mask, uint32_t& value);
    bool WriteWord(int cpu, uint32_t address, uint32_t value, uint32_t mask);

    // Scheduler hooks.
    void AdvanceTimers(uint32_t cycles, bool cpus_idle = false);
    // A CPU is about to run `cycles` of its own clock, counting `balance` down to 0: timer accesses until the
    // next AdvanceTimers see the time within that slice.
    void BeginSlice(int cpu, const int64_t& balance, uint32_t cycles) noexcept {
        slice_clocks_[cpu] = {&balance, cycles, 0u, cpu == 0 ? arm9_clock_shift_ : 0u};
    }
    void EndSlice(int cpu) noexcept { slice_clocks_[cpu].balance = nullptr; }
    void AttachCpus(arm::ArmCpu& arm9, arm::ArmCpu& arm7) noexcept { attached_cpus_ = {&arm9, &arm7}; }
    // ARM7 cycles for which `cpu`, at `pc`, certainly does nothing but ask whether the cartridge's next word is there.
    uint32_t CardWait(int cpu, uint32_t pc) const noexcept {
        const CardPoll& poll = card_polls_[cpu];
        const bool waits = pc - poll.pc < poll.loop_bytes && (time_ << (cpu == 0 ? arm9_clock_shift_ : 0u)) <= poll.at + poll.period &&
            !IrqAsserted(cpu) && card_.event_at() > time_;
        return waits ? static_cast<uint32_t>(std::min<uint64_t>(card_.event_at() - time_, 1u << 26)) : 0u;
    }
    // ARM7 cycles since power-on, at the instruction `cpu` is running.
    uint64_t Now(int cpu) const noexcept { return time_ + SlicePosition(cpu); }
    void StartLine(uint16_t vcount);
    void StartHBlank();
    // The geometry engine for `cycles` ARM7 cycles, with the DMA and IRQ its FIFO drives.
    void AdvanceGeometry(uint32_t cycles);
    // Clock cycles of `cpu` that DMA kept the bus busy since the last call.
    uint32_t TakeDmaCycles(int cpu) noexcept {
        const uint32_t cycles = dma_cycles_[cpu];
        dma_cycles_[cpu] = 0u;
        return cycles;
    }
    bool dma_cycles_pending() const noexcept { return (dma_cycles_[0] | dma_cycles_[1]) != 0u; }
    // ARM7 cycles until a timer, the cartridge slot or the SPI bus has something to do: a slice ends exactly there.
    uint32_t CyclesUntilEvent() const noexcept {
        const uint64_t device = std::min(card_.event_at() == GameCard::kNever ? GameCard::kNever : CardDeadline(), spi_.event_at()) - time_;
        uint32_t cycles = static_cast<uint32_t>(std::min<uint64_t>(device, 1u << 26));
        cycles = std::min(cycles, rtc_.CyclesUntilEvent());
        for (const TimerBatch& batch : timer_batches_) {
            cycles = std::min(cycles, batch.until_overflow - std::min(batch.pending, batch.until_overflow));
        }
        return cycles;
    }
    uint32_t CyclesUntilWifi() const noexcept { return wifi_.CyclesUntilSync(); }

    // IME && (IE & IF): the CPU takes an IRQ unless CPSR.I is set.
    bool IrqAsserted(int cpu) const noexcept {
        return ((cpus_[cpu].ie & cpus_[cpu].iflags) | (cpu == 1 ? irq2_pending_ : 0u)) != 0u && (cpus_[cpu].ime & 1u) != 0u; // the rarer one first
    }
    // Halt release: any enabled request (the ARM9's CP15 halt also needs IME).
    bool WakeRequested(int cpu) const noexcept {
        return ((cpus_[cpu].ie & cpus_[cpu].iflags) | (cpu == 1 ? irq2_pending_ : 0u)) != 0u && (cpu == 1 || (cpus_[cpu].ime & 1u) != 0u);
    }
    void RequestIrq(int cpu, uint32_t bits) noexcept { cpus_[cpu].iflags |= bits; }
    void RequestIrq2(uint32_t bits) noexcept;
    void TriggerNdma(int cpu, uint32_t mode);
    DsiCamera* dsi_camera() noexcept { return dsi_ ? &dsi_->cam : nullptr; }
    void AdvanceDsiCameraLine(uint32_t y);
    uint64_t dsi_sectors_read() const noexcept { return dsi_ ? dsi_->sdmmc.sectors_read() + dsi_->boot_sectors : 0; }
    void RecordDsiBootRead(uint32_t sectors) noexcept { if (dsi_) dsi_->boot_sectors += sectors; }
    void PrepareDsiNandDirectBoot() { if (dsi_) dsi_->sdmmc.PrepareDirectBoot(); }
    uint64_t dsi_aes_operations() const noexcept { return dsi_ ? dsi_->aes.operations() : 0; }
    uint64_t dsi_i2c_transactions() const noexcept { return dsi_ ? dsi_->i2c.transactions() : 0; }
    bool arm9_fast_clock() const noexcept { return arm9_clock_shift_ == 2u; }
    uint32_t Arm9ClockScale() const noexcept { return 1u << arm9_clock_shift_; }
    int MainRamPriority() const noexcept { return (exmem_shared_ >> 15u) & 1u; }
    bool ConsumeArm7HaltRequest() noexcept { return Consume(arm7_halt_requested_); }
    // The ARM7 wrote HALTCNT power-down mode 3: both CPUs, video and sound stop until an ARM7 IRQ.
    bool sleeping() const noexcept { return sleeping_; }
    void WakeUp() noexcept { sleeping_ = false; }
    // The clock runs on in sleep mode, and its alarms can end it.
    void AdvanceClock(uint32_t cycles) noexcept {
        rtc_.Advance(cycles);
        CollectClockIrq();
    }
    // Folding the console shut or open; opening it raises the ARM7's hinge IRQ.
    void SetLidClosed(bool closed) noexcept {
        if (lid_closed_ && !closed) {
            cpus_[1].iflags |= kIrqHinge;
        }
        lid_closed_ = closed;
    }
    bool lid_closed() const noexcept { return lid_closed_; }
    // The ARM7 wrote HALTCNT power-down mode 1: switch the console to GBA mode.
    bool gba_mode_requested() const noexcept { return gba_mode_requested_; }
    bool ConsumeGbaModeRequest() noexcept { return Consume(gba_mode_requested_); }
    uint16_t vcount() const noexcept { return vcount_; }
    uint16_t powcnt(int cpu) const noexcept { return cpus_[cpu].powcnt; }
    GameCard& card() noexcept { return card_; }
    Rtc& rtc() noexcept { return rtc_; }
    const Rtc& rtc() const noexcept { return rtc_; }
    const GameCard& card() const noexcept { return card_; }
    uint64_t firmware_revision() const noexcept { return spi_.firmware_revision(); }
    // The CPU that owns the GBA slot (EXMEMCNT bit 7): 0 = ARM9, 1 = ARM7.
    int Slot2Owner() const noexcept { return (exmem_shared_ & (1u << 7)) != 0u ? 1 : 0; }
    Sound& sound() noexcept { return sound_; }
    const Sound& sound() const noexcept { return sound_; }
    // Held buttons as input::GbaKey bits (A..L in bits 0-9, X in 10, Y in 11).
    void SetKeys(uint32_t held) noexcept {
        const std::array<bool, 2> before = {KeyCombinationHeld(0), KeyCombinationHeld(1)};
        held_keys_ = held;
        for (int cpu = 0; cpu < 2; ++cpu) {
            cpus_[cpu].iflags |= !before[cpu] && KeyCombinationHeld(cpu) ? kIrqKeypad : 0u;
        }
    }
    void SetTouch(bool down, uint16_t adc_x, uint16_t adc_y) noexcept {
        pen_down_ = down;
        spi_.SetTouch(down, adc_x, adc_y);
    }
    Spi& spi() noexcept { return spi_; }
    Wifi& wifi() noexcept { return wifi_; }
    // Interrupt registers, for bring-up reports.
    uint32_t ime(int cpu) const noexcept { return cpus_[cpu].ime; }
    uint32_t ie(int cpu) const noexcept { return cpus_[cpu].ie; }
    uint32_t iflags(int cpu) const noexcept { return cpus_[cpu].iflags; }

private:
    bool ReadDsiWord(int cpu, uint32_t address, uint32_t mask, uint32_t& value);
    void ServiceDsi();
    bool WriteDsiWord(int cpu, uint32_t address, uint32_t value, uint32_t mask);
    void RunNdma(int cpu, unsigned channel);
    struct NdmaChannel {
        std::array<uint32_t, 7> regs{};
        uint32_t source = 0;
        uint32_t destination = 0;
        uint32_t remaining = 0;
    };
    struct DsiIo {
        DsiAes aes;
        DsiCamera cam;
        DsiI2c i2c;
        DsiSdMmc sdmmc;
        DsiSdMmc sdio;
        DsiWifiSdio wifi_sdio;
        uint64_t boot_sectors = 0;
        uint32_t gpio = 0, gpio_wifi = 0, sound_ext = 0, mic = 0, camera = 0;
        std::array<uint32_t, 16> dsp{};
        bool servicing = false, service_again = false;
        std::array<std::array<uint32_t, 10>, 2> scfg{};
        std::array<std::array<NdmaChannel, 4>, 2> ndma{};
        std::array<uint32_t, 2> ndmagcnt{};
        uint32_t ie2 = 0;
        uint32_t if2 = 0;
    };
    std::unique_ptr<DsiIo> dsi_;
    uint32_t irq2_pending_ = 0;
    uint32_t arm9_clock_shift_ = 1;
    bool running_ndma_ = false; // A DMA write may target DMA registers.
    struct DmaChannel {
        uint32_t source = 0;      // SAD register
        uint32_t destination = 0; // DAD register
        uint32_t control = 0;     // DMACNT: word count (low bits) and control (high bits)
        uint32_t internal_source = 0;
        uint32_t internal_destination = 0;
        uint32_t internal_count = 0;
    };

    struct CpuIo {
        uint32_t ime = 0;
        uint32_t ie = 0;
        uint32_t iflags = 0;
        uint16_t dispstat = 0;
        uint16_t keycnt = 0;
        uint8_t postflg = 0;
        uint8_t padding = 0; // no gap whose leftovers would get into save states
        uint16_t exmem_local = 0; // EXMEMCNT bits 0-6 are per CPU
        uint16_t powcnt = 0;
        uint16_t padding_middle = 0;
        Timers timers{};
        std::array<DmaChannel, 4> dma{};
    };

    static bool Consume(bool& flag) noexcept {
        if (!flag) { // asked after every instruction: do not write each time
            return false;
        }
        flag = false;
        return true;
    }
    static uint32_t Merge(uint32_t old_value, uint32_t value, uint32_t mask) noexcept {
        return (old_value & ~mask) | (value & mask);
    }
    void CollectIpcIrqs() noexcept;
    void CollectClockIrq() noexcept;
    // KEYCNT enables its IRQ and its button condition is met; the IRQ comes when that becomes true.
    bool KeyCombinationHeld(int cpu) const noexcept;
    uint32_t SlicePosition(int cpu) const noexcept;
    void SyncTimers(int cpu) noexcept;  // brings them up to the CPU's current instruction
    void FlushTimers(int cpu) noexcept; // counts the cycles saved up in timer_batches_
    void ChargeDma(int cpu, uint32_t source, uint32_t destination, uint32_t units, bool wide) noexcept;
    static uint32_t DmaStartMode(int cpu, uint32_t control) noexcept;
    void WriteDma(int cpu, uint32_t channel, uint32_t field, uint32_t value, uint32_t mask);
    void RunDma(int cpu, uint32_t channel);
    void TriggerDma(int cpu, uint32_t mode);
    void UpdateVCountMatch(int cpu) noexcept;
    // The CPU that owns the NDS slot (EXMEMCNT bit 11).
    int CardOwner() const noexcept { return (exmem_shared_ & (1u << 11)) != 0u ? 1 : 0; }
    void PumpCardDma();
    // The DMA channel that waits for the cartridge's words; null: the program reads them itself.
    const DmaChannel* CardDma() const noexcept;
    void SyncCard(int cpu) noexcept; // brings the cartridge up to the CPU's current instruction
    void SkipCardPolls(int cpu, uint32_t romctrl) noexcept;
    uint64_t CardDeadline() const noexcept;
    uint16_t ExtKeys() const noexcept;
    void AssertGeometryIrq() noexcept;
    // Geometry command DMA (ARM9 start mode 7): 112-word bursts while the FIFO is less than half full.
    void PumpGeometryDma();
    void RaiseCardIrq() noexcept;

    MemoryBus& memory_;
    std::array<CpuIo, 2> cpus_{};
    Ipc ipc_{};
    GameCard card_{};
    Spi spi_{};
    MathUnit math_{};
    Rtc rtc_{};
    Wifi wifi_{};
    Sound sound_{memory_}; // ARM7 sound registers 400h-51Fh
    std::array<uint32_t, 4> dma_fill_{};      // ARM9 DMA fill data (40000E0h-40000EFh)
    uint16_t exmem_shared_ = 0;               // EXMEMCNT bits 7-15, set by the ARM9 only
    uint16_t wifiwaitcnt_ = 0;
    uint16_t rcnt_ = 0; // ARM7 RCNT: only its SI line leads anywhere, to the clock
    uint32_t held_keys_ = 0;
    bool pen_down_ = false;
    bool pumping_geometry_dma_ = false; // its writes to GXFIFO come back through WriteWord
    std::array<bool, 4> display_dma_started_{}; // ARM9 main memory display DMA: running since a line 0
    uint16_t vcount_ = 0;
    bool arm7_halt_requested_ = false;
    bool gba_mode_requested_ = false;
    bool sleeping_ = false;
    bool lid_closed_ = false;
    std::array<uint32_t, 2> dma_cycles_{};
    uint64_t time_ = 0u; // ARM7 cycles since power-on, at the start of this slice
    std::array<uint64_t, 2> math_busy_until_{}; // the divider, the square root
    struct SliceClock {
        const int64_t* balance = nullptr; // null between slices
        uint32_t cycles = 0u;
        uint32_t timers_done = 0u;        // ARM7 cycles of this slice the timers already counted
        uint32_t shift = 0u;              // A clock switch takes effect at the next slice.
    };
    std::array<SliceClock, 2> slice_clocks_{};
    // The last time a CPU asked for a word that had not come, in its own cycles.
    struct CardPoll {
        uint32_t pc = 0u;
        uint64_t at = 0u;
        uint64_t period = 0u; // since the time before
        uint32_t loop_bytes = 0u; // from `pc` on, when the program is known to ask again and again
        bool checked = false;     // whether it does
    };
    std::array<CardPoll, 2> card_polls_{};
    std::array<arm::ArmCpu*, 2> attached_cpus_{};
    // The timers count in one go at the next overflow or register access.
    struct TimerBatch {
        uint32_t pending = 0u;
        uint32_t until_overflow = 0u;
    };
    std::array<TimerBatch, 2> timer_batches_{};
};

} // namespace emugbds::inds
