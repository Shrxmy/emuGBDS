#pragma once

#include "emugbds/arm/Bus.h"
#include "emugbds/core/RomImage.h"
#include "emugbds/ingba/Apu.h"
#include "emugbds/ingba/Backup.h"
#include "emugbds/ingba/CartRtc.h"
#include "emugbds/ingba/MotionSensors.h"
#include "emugbds/ingba/Serial.h"
#include "emugbds/ingba/SolarSensor.h"

#include <algorithm>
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

class Core;

// Everything on the system bus but the CPU and the LCD circuit. It also keeps the console's clock: whatever happens by
// itself (LCD steps, timer overflows, DMA, interrupts) has its time, and Elapse runs it then, in order.
class MemoryBus final : public arm::IBus {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    // `in_bios_call`: the CPU is inside a BIOS function, so only the BIOS it began in can finish it.
    void SyncState(core::StateStream& s, bool in_bios_call);
    MemoryBus();
    bool LoadBios(const std::filesystem::path& bios_path, std::string& error);
    bool LoadRom(const std::filesystem::path& rom_path, std::string& error);
    bool HasBios() const noexcept { return bios_loaded_; }
    // From the next instruction on: the loaded file (if there is one), or the built-in replacement.
    void UseBiosFile(bool use);
    bool HasBiosFile() const noexcept { return !bios_file_.empty(); }
    // Whether the last opcode the BIOS gave the CPU is the built-in one's at `pc`, and not the file's.
    bool RanBuiltInBios(uint32_t pc) const;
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
    // The machine this bus is part of (without one: just the memory and the devices on it).
    void Attach(Core& core, arm::ArmCpu& cpu) noexcept {
        core_ = &core;
        cpu_ = &cpu;
    }
    uint64_t now() const noexcept { return now_; } // in CPU cycles
    // Time passes for everything but the CPU.
    EMUGBDS_ALWAYS_INLINE void Elapse(uint32_t cycles) {
        now_ += cycles;
        if (now_ >= next_event_) {
            RunEvents();
        }
    }
    uint32_t CyclesToNextEvent() const noexcept { return static_cast<uint32_t>(std::min<uint64_t>(next_event_ - now_, 0x10000u)); }
    // When Core::OnLcdEvent is next called.
    void SetLineStart(uint64_t time) noexcept { line_start_ = time; }
    void SetLcdEvent(uint64_t time) noexcept {
        lcd_event_ = time;
        RefreshNextEvent();
    }
    // Counts the timers, and plays the sound, up to now.
    void SyncTimers() const { const_cast<MemoryBus*>(this)->SyncTimers(now_); }
    uint32_t CyclesUntilTimerOverflow() const noexcept {
        return timer_event_ == kNever ? 0xFFFFFFFFu : static_cast<uint32_t>(timer_event_ - now_);
    }
    // Something other than the CPU's next instruction may be due: DMA, an interrupt, a halt or the end of a frame.
    bool attention() const noexcept { return attention_; }
    void set_attention(bool wanted) noexcept { attention_ = wanted; }
    // The CPU sees an enabled interrupt request (its own interrupt disable bit aside).
    bool interrupt_line() const noexcept { return interrupt_line_; }
    void RequestHalt(bool stop) noexcept {
        halt_requested_ = true;
        stop_requested_ = stop;
        attention_ = true;
    }
    // The halt requested last is STOP.
    bool stop_requested() const noexcept { return stop_requested_; }
    bool ConsumeHaltRequest() noexcept {
        if (!halt_requested_) { // asked after every instruction, so the usual answer writes nothing
            return false;
        }
        halt_requested_ = false;
        return true;
    }
    // Channels with this start timing (1 = V-Blank, 2 = H-Blank, 3 = video capture) start now.
    void TriggerDmaTiming(uint32_t timing_code);
    void StartVideoCapture() noexcept;
    void StopVideoCapture() noexcept;
    bool dma_ready() const noexcept { return dma_ready_ != 0u; }
    bool dma_due() const noexcept { return dma_event_ != kNever; } // in a few cycles
    // Does the transfers that are due, for as long as they take, or until PauseDma.
    void RunDma();
    void PauseDma(bool pause) noexcept { dma_paused_ = pause; }

    // For the video circuit: registers as written (also write-only ones) and its memories.
    uint16_t Io16(uint32_t address) const noexcept {
        uint16_t value;
        std::memcpy(&value, &io_[address & (kIoSize - 2u)], sizeof(value));
        return value;
    }
    uint32_t Io32(uint32_t address) const noexcept { return Io16(address) | (static_cast<uint32_t>(Io16(address + 2u)) << 16u); }
    const uint8_t* video_registers() const noexcept { return io_.data(); } // from 4000000h
    const uint8_t* palette() const noexcept { return palette_.data(); }
    const uint8_t* vram() const noexcept { return vram_.data(); }
    const uint8_t* oam() const noexcept { return oam_.data(); }
    // True once after palette or OAM memory was written.
    bool ConsumePaletteWrites() noexcept { return std::exchange(palette_written_, false); }
    bool ConsumeOamWrites() noexcept { return std::exchange(oam_written_, false); }
    // Bits 0-3: BG2X, BG2Y, BG3X, BG3Y were written since the last call.
    uint8_t ConsumeAffineWrites() noexcept { return std::exchange(affine_written_, uint8_t{0u}); }
    void SetInterruptRequest(uint16_t flags) noexcept { SetInterruptRequest(flags, now_); }
    void SetInterruptRequest(uint16_t flags, uint64_t time) noexcept;
    uint64_t dispcnt_write_count() const noexcept { return dispcnt_write_count_; }
    uint16_t last_dispcnt_written() const noexcept { return last_dispcnt_written_; }
    Apu& apu() noexcept { return apu_; }
    // The cartridge save chip; LoadRom picks its type and loads <rom>.sav.
    Backup& backup() noexcept { return backup_; }
    const Backup& backup() const noexcept { return backup_; }
    // GBATEK "GBA Cartridge Header": game codes beginning with U are the cartridges with a solar sensor.
    bool HasSolarSensor() const noexcept { return GameCodeLetter() == 'U'; }
    void set_sunlight(uint32_t percent) noexcept { solar_.set_sunlight(percent); }
    bool HasGyroSensor() const noexcept { return GameCodeLetter() == 'R'; }
    bool HasTiltSensor() const noexcept { return GameCodeLetter() == 'K'; }
    // The way the player moves the console, -100 to 100 %: right or clockwise, and towards the player.
    void set_motion(int32_t x, int32_t y) noexcept {
        gyro_.set_turn(x);
        tilt_.set_tilt(x, y);
    }
    // The motor of WarioWare: Twisted! and Drill Dozer, on GPIO bit 3. On solar cartridges that pin is the sensor's.
    // Core::rumble_active() checks rumble_latched() too so short sub-frame ticks (like Twisted!'s menu clicks) aren't missed.
    bool rumble_active() const noexcept { return !HasSolarSensor() && (gpio_data_ & gpio_direction_ & 8u) != 0u; }
    bool rumble_latched() const noexcept { return rumble_latched_; }
    void ResetRumbleLatch() noexcept { rumble_latched_ = false; }
    // The other consoles on the cable, or null for nothing plugged in. `link` has to outlive its use here.
    void SetMultiplayerLink(MultiplayerLink* link);
    void SetWirelessAdapter(bool selected);
    CartRtc& rtc() noexcept { return rtc_; }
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
    void SetPostFlg(uint8_t value) noexcept { postflg_ = value; }
    void SetCpuInBios(bool in_bios) noexcept { cpu_in_bios_ = in_bios; }
    void SetBiosLatch(uint32_t value) noexcept { bios_latch_ = value; }
    // GBATEK "GBA Memory Map" cycles and WAITCNT cartridge waitstates.
    uint32_t AccessCycles(uint32_t address, uint32_t width, bool sequential, bool code) const override;
    const arm::AccessTimes* access_times() const override { return &access_times_; }
    const arm::FastMemory* fast_memory() const override { return &fast_memory_; }

private:
    uint8_t GameCodeLetter() const noexcept { return rom_.size() > 0xACu ? rom_[0xACu] : uint8_t{0u}; }
    void OnDmaControlWrite(uint32_t channel, uint8_t previous_control_high);
    void RequestSoundDma(uint32_t fifo);
    uint32_t OpenBus() const;
    // KEYCNT enables its IRQ and its button condition is met; the IRQ comes when that becomes true.
    bool KeyCombinationHeld() const noexcept;
    void WriteKeyCnt(uint16_t value) noexcept;
    // The serial port (Serial.cpp), 4000120h-400015Bh.
    static bool InSerial(uint32_t address) noexcept {
        return address - 0x04000120u < 0x3Cu && (address & ~3u) != 0x04000130u; // the keypad is in between
    }
    uint16_t ReadSerial(uint32_t address) const noexcept;
    void WriteSerial(uint32_t address, uint16_t value) noexcept;
    void FinishSerial() noexcept;
    void SyncSerial(core::StateStream& s);
    bool InMultiplayer() const noexcept;
    void UpdateMultiplayer() noexcept;
    void BeginMultiplayer(uint8_t players, uint32_t cycles) noexcept;
    void FinishMultiplayer() noexcept;
    void ScheduleMultiplayer() noexcept;
    void StepMultiplayer();
    void ExchangeMultiplayer();
    bool InLinkedSerial() const noexcept;
    void ExchangeLinkedSerial();
    void ReceiveLinkedSerial(const MultiplayerPacket& packet);
    void StartUart() noexcept;
    uint32_t TransferRfu(uint32_t word);
    void ExecuteRfu();
    void ReceiveRfu(const MultiplayerPacket& packet);
    static constexpr uint64_t kNever = ~uint64_t{0};
    // Called by every access whose moment matters: lets the time pass that the CPU has spent since its last one.
    void CatchUp() const;
    EMUGBDS_NEVER_INLINE void RunEvents();
    void RefreshNextEvent() noexcept;
    // After any change of IE, IF or IME.
    void RefreshInterruptLine(uint64_t time) noexcept;
    // Makes the access being made (`width` bytes, by the CPU or DMA) wait for the LCD circuit to leave that memory alone.
    void WaitForVideo(uint32_t address, uint32_t width) const;
    void Stall(uint32_t cycles) const;
    // nba-emu's hw-test ppu/vram-mirror: the mirror at 6018000h is sprite memory, but its first half is the background's in bitmap modes.
    bool VramAnswers(uint32_t address) const noexcept {
        return (address & 0x0001C000u) != 0x00018000u || (io_[0] & 7u) < 3u;
    }
    // The LCD circuit may be reading VRAM, OAM and the palette.
    bool VideoMemoryBusy() const noexcept;
    bool BackgroundsRead(uint32_t line_cycle) const noexcept;
    bool ObjectsRead(uint32_t line_cycle, bool oam) const noexcept;
    void ScheduleObjects(uint32_t line) const noexcept;
    uint32_t LineCycle() const noexcept;
    void RequestDma(uint32_t channel, uint32_t delay) noexcept;
    void RefreshDmaEvent() noexcept;
    void StepDma(uint32_t channel);
    uint32_t BeginDmaAccess(uint32_t address, bool wide, bool first);
    void FinishDma(uint32_t channel) noexcept;
    uint32_t ReadDmaUnit(uint32_t channel, uint32_t source, bool wide);
    uint16_t ReadIo16Direct(uint32_t address) const;
    uint32_t ReadIo32Direct(uint32_t address) const;
    void WriteIo16Direct(uint32_t address, uint16_t value);
    void WriteIo32Direct(uint32_t address, uint32_t value);
    static bool DecodeTimerCountAddress(uint32_t address, uint32_t& timer, bool& high_byte) noexcept;
    void IncrementTimer(uint32_t timer, uint32_t increments) noexcept;
    void SyncTimers(uint64_t time);
    void SyncOlderClock(core::StateStream& s);
    void StepTimers(uint32_t cycles);
    uint32_t ComputeCyclesUntilTimerOverflow() const noexcept;
    void RefreshTimerEvent() noexcept;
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
    SolarSensor solar_{};
    GyroSensor gyro_{};
    TiltSensor tilt_{};
    uint8_t gpio_data_ = 0u;      // 80000C4h, as written
    bool rumble_latched_ = false; // catches short sub-frame motor pulses like WarioWare Twisted
    uint8_t gpio_direction_ = 0u; // 80000C6h: 1 = output from the GBA
    uint8_t gpio_control_ = 0u;   // 80000C8h: bit 0 = registers readable
    std::array<uint8_t, kPaletteSize> palette_{};
    std::array<uint8_t, kVramSize> vram_{};
    std::array<uint8_t, kOamSize> oam_{};
    std::array<uint8_t, kIoSize> io_{};
    bool bios_loaded_ = false; // bios_ is the file: a state made without one goes on with the replacement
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
    bool palette_written_ = true;
    bool oam_written_ = true;
    uint8_t affine_written_ = 0u;
    Core* core_ = nullptr;
    arm::ArmCpu* cpu_ = nullptr; // also the one whose prefetched opcode shows up where nothing drives the bus

    uint64_t now_ = 0u;
    uint64_t line_start_ = 0u;
    uint64_t next_event_ = kNever; // the first of the following
    uint64_t lcd_event_ = kNever;
    uint64_t timer_event_ = kNever;
    uint64_t dma_event_ = kNever;
    uint64_t serial_event_ = kNever; // the end of a transfer
    uint64_t multiplayer_event_ = kNever;
    std::array<uint64_t, 4u> interrupt_changes_{kNever, kNever, kNever, kNever}; // when interrupt_line_ will flip
    bool attention_ = true;
    bool interrupt_requested_ = false; // IME and an enabled flag, now
    bool interrupt_line_ = false;      // the same as the CPU sees it, a little later
    std::array<uint16_t, 4u> timer_reload_{};
    std::array<uint16_t, 4u> timer_counters_{};
    std::array<uint16_t, 4u> timer_control_{};
    uint64_t timers_synced_ = 0u; // the counters and the sound are as of this time
    std::array<uint32_t, 4u> dma_source_{};       // Internal DMA counters latched on enable.
    std::array<uint32_t, 4u> dma_destination_{};
    std::array<uint16_t, 4u> dma_count_{};
    std::array<uint32_t, 4u> dma_remaining_{}; // units of a transfer that has begun
    std::array<uint32_t, 4u> dma_latch_{};     // what each channel read last
    uint32_t dma_rom_address_ = 0u;            // where the cartridge has counted to in this transfer, 0 before it is used
    uint64_t dma_began_ = 0u;
    std::array<uint64_t, 4u> dma_due_{kNever, kNever, kNever, kNever};
    uint8_t dma_ready_ = 0u; // channels that want the bus
    uint8_t dma_timed_ = 0u; // of those, the ones that were not started by their enable bit
    uint8_t dma_last_ = kNoChannel;
    bool dma_running_ = false; // DMA has the bus, also while it is paused
    bool dma_paused_ = false;
    bool video_capture_ = false; // DMA3 was set up for it when the frame began
    mutable bool dma_drives_bus_ = false; // nothing was on the bus since the last transfer
    static constexpr uint8_t kNoChannel = 4u;
    Apu apu_{};
    // When the LCD circuit reads sprite memory: a bit for every second cycle of one line.
    struct ObjectSchedule {
        uint32_t line = 0xFFFFFFFFu;
        std::array<uint64_t, 10u> oam{};
        std::array<uint64_t, 10u> vram{};
    };
    mutable ObjectSchedule object_schedule_{};
    std::vector<uint8_t> bios_file_;
    MultiplayerPort multiplayer_{};
    mutable SerialPort serial_{}; // UART reads consume the receive FIFO
};

} // namespace emugbds::ingba
