#pragma once

#include "emugbds/arm/Bus.h"
#include "emugbds/core/RomImage.h"
#include "emugbds/ingba/Apu.h"
#include "emugbds/ingba/Backup.h"
#include "emugbds/ingba/CartRtc.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::arm {
class ArmCpu;
}

namespace emugbds::ingba {

class MemoryBus final : public arm::IBus {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    MemoryBus();
    bool LoadBios(const std::filesystem::path& bios_path, std::string& error);
    bool LoadRom(const std::filesystem::path& rom_path, std::string& error);
    bool HasBios() const noexcept { return bios_loaded_; }
    void ApplyKeyInputMasks(uint32_t press_mask, uint32_t release_mask) noexcept;
    uint16_t keyinput_state() const noexcept { return keyinput_state_; }
    void SetLcdStatus(uint16_t vcount, bool vblank, bool hblank, bool vcounter_match) noexcept;
    EMUGBDS_ALWAYS_INLINE uint16_t PendingInterrupts() const noexcept {
        if ((io_[0x208u] & 0x01u) == 0u) {
            return 0u;
        }
        uint16_t ie = 0u;
        uint16_t iflags = 0u;
        std::memcpy(&ie, &io_[0x200u], sizeof(ie));
        std::memcpy(&iflags, &io_[0x202u], sizeof(iflags));
        return static_cast<uint16_t>(ie & iflags);
    }
    bool HasEnabledInterruptRequest(uint16_t mask = 0xFFFFu) const noexcept {
        uint16_t ie = 0u;
        uint16_t iflags = 0u;
        std::memcpy(&ie, &io_[0x200u], sizeof(ie));
        std::memcpy(&iflags, &io_[0x202u], sizeof(iflags));
        return (ie & iflags & mask) != 0u;
    }
    void AdvanceTimers(uint32_t cycles);
    void AddTimerCycles(uint32_t cycles) {
        pending_timer_cycles_ += cycles;
        if (pending_timer_cycles_ >= cycles_to_next_timer_overflow_) {
            FlushTimersImpl();
        }
    }
    void FlushTimers() const {
        if (pending_timer_cycles_ != 0u) {
            const_cast<MemoryBus*>(this)->FlushTimersImpl();
        }
    }
    uint32_t CyclesUntilTimerOverflow() const noexcept;
    // The halt requested last is STOP.
    bool stop_requested() const noexcept { return stop_requested_; }
    bool ConsumeHaltRequest() noexcept {
        if (!halt_requested_) { // asked after every instruction, so the usual answer writes nothing
            return false;
        }
        halt_requested_ = false;
        return true;
    }
    // True once after a write that changes the picture or the VCOUNT compare target; what it was follows below.
    bool ConsumeLcdWrite() noexcept {
        if (!lcd_written_) {
            return false;
        }
        lcd_written_ = false;
        return true;
    }
    // The video registers (4000000h-4000057h) before the first change since ForgetVideoWrites, or null.
    const uint8_t* previous_video_registers() const noexcept { return video_written_ ? previous_video_registers_.data() : nullptr; }
    const uint8_t* video_registers() const noexcept { return io_.data(); }
    // The affine reference points written before that change, as ConsumeAffineWrites gives them.
    uint8_t ConsumePreviousAffineWrites() noexcept { return std::exchange(previous_affine_written_, uint8_t{0u}); }
    void ForgetVideoWrites() noexcept {
        affine_written_ = static_cast<uint8_t>(affine_written_ | ConsumePreviousAffineWrites());
        video_written_ = false;
    }
    // True once after the VCOUNT compare target in DISPSTAT is written.
    bool ConsumeVCountTargetWrite() noexcept {
        if (!vcount_target_written_) {
            return false;
        }
        vcount_target_written_ = false;
        return true;
    }
    void TriggerDmaTiming(uint32_t timing_code);
    void StopVideoCaptureDma() noexcept;
    // Cycles DMA still holds the bus for; the CPU must not run until they are consumed.
    uint32_t dma_cycles() const noexcept { return dma_cycles_; }
    void ConsumeDmaCycles(uint32_t cycles) noexcept { dma_cycles_ -= cycles; }
    // The CPU whose prefetched opcode shows up where nothing drives the bus (null: zeros).
    void SetOpenBusCpu(const arm::ArmCpu* cpu) noexcept { open_bus_cpu_ = cpu; }

    // For the video circuit: registers as written (also write-only ones) and its memories.
    uint16_t Io16(uint32_t address) const noexcept {
        uint16_t value;
        std::memcpy(&value, &io_[address & (kIoSize - 2u)], sizeof(value));
        return value;
    }
    uint32_t Io32(uint32_t address) const noexcept { return Io16(address) | (static_cast<uint32_t>(Io16(address + 2u)) << 16u); }
    const uint8_t* palette() const noexcept { return palette_.data(); }
    const uint8_t* vram() const noexcept { return vram_.data(); }
    const uint8_t* oam() const noexcept { return oam_.data(); }
    // True once after palette or OAM memory was written.
    bool ConsumePaletteWrites() noexcept { return std::exchange(palette_written_, false); }
    bool ConsumeOamWrites() noexcept { return std::exchange(oam_written_, false); }
    // Bits 0-3: BG2X, BG2Y, BG3X, BG3Y were written since the last call.
    uint8_t ConsumeAffineWrites() noexcept { return std::exchange(affine_written_, uint8_t{0u}); }
    void SetInterruptRequest(uint16_t flags) noexcept;
    void AcknowledgeInterruptFlags(uint16_t flags) noexcept;
    uint64_t dispcnt_write_count() const noexcept { return dispcnt_write_count_; }
    uint16_t last_dispcnt_written() const noexcept { return last_dispcnt_written_; }
    Apu& apu() noexcept { return apu_; }
    // The cartridge save chip; LoadRom picks its type and loads <rom>.sav.
    Backup& backup() noexcept { return backup_; }
    const Backup& backup() const noexcept { return backup_; }
    const Apu& apu() const noexcept { return apu_; }

    uint8_t Read8(uint32_t address) const override;
    uint16_t Read16(uint32_t address) const override;
    uint32_t Read32(uint32_t address) const override;
    void Write8(uint32_t address, uint8_t value) override;
    void Write16(uint32_t address, uint16_t value) override;
    void Write32(uint32_t address, uint32_t value) override;
    uint16_t Read16Unaligned(uint32_t address) const override;
    uint32_t Read32Unaligned(uint32_t address) const override;
    void Write16Unaligned(uint32_t address, uint16_t value) override;
    void Write32Unaligned(uint32_t address, uint32_t value) override;
    uint16_t Fetch16(uint32_t address) const override;
    uint32_t Fetch32(uint32_t address) const override;
    void SetCpuInBios(bool in_bios) noexcept { cpu_in_bios_ = in_bios; }
    void SetBiosLatch(uint32_t value) noexcept { bios_latch_ = value; }
    // GBATEK "GBA Memory Map" cycles and WAITCNT cartridge waitstates.
    uint32_t AccessCycles(uint32_t address, uint32_t width, bool sequential, bool code) const override;
    const arm::AccessTimes* access_times() const override { return &access_times_; }
    const arm::FastMemory* fast_memory() const override { return &fast_memory_; }

private:
    void TryStartImmediateDma(uint32_t control_high_address, uint8_t previous_control_high);
    void ExecuteDmaTransfer(uint32_t channel, bool timed_trigger);
    void RequestSoundDma(uint32_t fifo);
    uint32_t OpenBus() const;
    // KEYCNT enables its IRQ and its button condition is met; the IRQ comes when that becomes true.
    bool KeyCombinationHeld() const noexcept;
    void WriteKeyCnt(uint16_t value) noexcept;
    uint16_t ReadIo16Direct(uint32_t address) const;
    uint32_t ReadIo32Direct(uint32_t address) const;
    void WriteIo16Direct(uint32_t address, uint16_t value);
    void WriteIo32Direct(uint32_t address, uint32_t value);
    static bool DecodeTimerCountAddress(uint32_t address, uint32_t& timer, bool& high_byte) noexcept;
    void IncrementTimer(uint32_t timer, uint32_t increments) noexcept;
    void FlushTimersImpl();
    void AdvanceTimersNow(uint32_t cycles);
    void StepTimers(uint32_t cycles);
    uint32_t ComputeCyclesUntilTimerOverflow() const noexcept;
    void RefreshTimerOverflow() noexcept { cycles_to_next_timer_overflow_ = ComputeCyclesUntilTimerOverflow(); }
    uint8_t Read8Slow(uint32_t address) const;
    uint16_t Read16Slow(uint32_t address) const;
    uint32_t Read32Slow(uint32_t address) const;
    bool RomMirrors() const noexcept;
    uint8_t ReadRom(uint32_t address) const noexcept;
    void RefreshFastPages() noexcept;
    void RefreshGpioPage() noexcept;
    // An EEPROM sits in the top of the ROM area: all of D000000h-DFFFFFFh for ROMs up to 16 MiB,
    // else DFFFF00h-DFFFFFFh (GBATEK "GBA Cart Backup EEPROM").
    // GPIO registers at 80000C4h-80000C9h; reads reach them only in read/write mode (control bit 0).
    static bool InGpio(uint32_t address) noexcept { return address - 0x080000C4u < 6u; }
    uint8_t ReadGpio(uint32_t address) const noexcept;
    void WriteGpio(uint32_t address, uint16_t value) noexcept;
    bool InEepromWindow(uint32_t address) const noexcept {
        return backup_.type() == BackupType::Eeprom && (address >> 24u) == 0x0Du &&
            (rom_.size() <= 0x01000000u || address >= 0x0DFFFF00u);
    }
    static constexpr size_t kPaletteSize = 0x00000400u;
    static constexpr size_t kVramSize = 0x00018000u;
    static constexpr size_t kOamSize = 0x00000400u;
    static constexpr size_t kIoSize = 0x00000400u;

    std::vector<uint8_t> bios_; // the loaded file, or the built-in replacement
    std::vector<uint8_t> ewram_;
    std::vector<uint8_t> iwram_;
    core::RomImage rom_;
    // EEPROM reads shift the chip's serial output, so const reads may change it.
    mutable Backup backup_{};
    // shortcut: every cartridge gets the GPIO port with an RTC; games without one never enable it.
    CartRtc rtc_{};
    uint8_t gpio_data_ = 0u;      // 80000C4h, as written
    uint8_t gpio_direction_ = 0u; // 80000C6h: 1 = output from the GBA
    uint8_t gpio_control_ = 0u;   // 80000C8h: bit 0 = registers readable
    std::array<uint8_t, kPaletteSize> palette_{};
    std::array<uint8_t, kVramSize> vram_{};
    std::array<uint8_t, kOamSize> oam_{};
    std::array<uint8_t, kIoSize> io_{};
    bool bios_loaded_ = false;
    bool cpu_in_bios_ = true;
    mutable uint32_t bios_latch_ = 0xE129F000u;
    uint16_t keyinput_state_ = 0x03FFu;
    uint8_t postflg_ = 0x00u;
    uint16_t waitcnt_ = 0x4317u;
    arm::AccessTimes access_times_{}; // AccessCycles as a table, rebuilt on WAITCNT writes
    std::vector<const uint8_t*> read_pages_;
    std::vector<uint8_t*> write_pages_;
    arm::FastMemory fast_memory_{};
    void RefreshAccessTimes() noexcept;
    uint64_t dispcnt_write_count_ = 0;
    uint16_t last_dispcnt_written_ = 0;
    bool halt_requested_ = false;
    bool stop_requested_ = false;
    bool lcd_written_ = false;
    bool vcount_target_written_ = false;
    bool palette_written_ = true;
    bool oam_written_ = true;
    uint8_t affine_written_ = 0u;
    uint32_t dma_cycles_ = 0u;
    const arm::ArmCpu* open_bus_cpu_ = nullptr;
    std::array<uint16_t, 4u> timer_reload_{};
    std::array<uint16_t, 4u> timer_counters_{};
    std::array<uint16_t, 4u> timer_control_{};
    std::array<uint32_t, 4u> timer_prescaler_phase_{};
    mutable uint32_t pending_timer_cycles_ = 0u;
    uint32_t cycles_to_next_timer_overflow_ = 0xFFFFFFFFu;
    std::array<uint32_t, 4u> dma_source_{};       // Internal DMA counters latched on enable.
    std::array<uint32_t, 4u> dma_destination_{};
    std::array<uint16_t, 4u> dma_count_{};
    Apu apu_{};
    // Last, away from what every instruction touches.
    bool video_written_ = false;
    std::array<uint8_t, 0x58u> previous_video_registers_{};
    uint8_t previous_affine_written_ = 0u;
};

} // namespace emugbds::ingba
