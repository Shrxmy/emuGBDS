#pragma once

#include "emugbds/core/Types.h"
#include "emugbds/ingb/Cartridge.h"
#include "emugbds/ingb/Timers.h"
#include "emugbds/ingb/Ppu.h"
#include "emugbds/ingb/Apu.h"
#include "emugbds/ingb/Serial.h"
#include "emugbds/ingb/Sgb.h"
#include <array>
#include <functional>
#include <memory>

namespace emugbds::ingb {

using RomPatch = core::GbRomPatch;

class MemoryBus {
public:
    void Reset();
    void SetCgb(bool cgb, bool compatibility) noexcept;
    bool SwitchSpeed() noexcept;
    bool double_speed() const noexcept { return double_speed_; }
    uint64_t dots() const noexcept { return dots_; }
    Apu& apu() noexcept { return apu_; }
    const Apu& apu() const noexcept { return apu_; }
    bool LoadBootRom(const std::vector<uint8_t>& bytes, std::string& error);
    void SetRomPatches(std::vector<RomPatch> patches) { rom_patches_ = std::move(patches); }
    void ClearRomPatches() noexcept { rom_patches_.clear(); }
    uint8_t Read8(uint16_t address) const noexcept;
    void Write8(uint16_t address, uint8_t value);
    uint8_t CpuRead8(uint16_t address);
    void CpuWrite8(uint16_t address, uint8_t value);
    void TickM();
    void RequestInterrupt(unsigned bit) noexcept { interrupt_flags_ |= static_cast<uint8_t>(1u << bit); }
    uint8_t PendingInterrupts() const noexcept { return interrupt_enable_ & interrupt_flags_ & 0x1F; }
    void AcknowledgeInterrupt(unsigned bit) noexcept { interrupt_flags_ &= static_cast<uint8_t>(~(1u << bit)); }
    void SetButtons(uint8_t pressed) noexcept;
    uint8_t buttons() const noexcept { return buttons_; }
    void SetSerialCapture(std::function<void(uint8_t)> capture) { serial_capture_ = std::move(capture); }
    uint64_t m_cycles() const noexcept { return m_cycles_; }
    bool dma_active() const noexcept { return dma_index_ < 160; }
    bool boot_mapped() const noexcept { return boot_mapped_; }
    const Cartridge& cartridge() const noexcept { return cartridge_; }
    Cartridge& cartridge() noexcept { return cartridge_; }
    bool rumble_active() const noexcept { return cartridge_.rumble_active(); }
    Ppu& ppu() noexcept { return ppu_; }
    const Ppu& ppu() const noexcept { return ppu_; }
    Timers& timers() noexcept { return timers_; }
    SerialPort& serial() noexcept { return serial_; }
    // Null on anything but a Super Game Boy.
    Sgb* sgb() const noexcept { return sgb_.get(); }
    void SetSgb(bool on) { sgb_ = on ? std::make_unique<Sgb>() : nullptr; }
    void SyncState(core::StateStream& s);

private:
    void HdmaBlock();
    size_t WramOffset(uint16_t address) const noexcept;
    uint8_t Joypad() const noexcept;
    void TickSerial(unsigned dots);
    // A CGB running a CGB game; one running an older game hides what the DMG did not have.
    bool color_mode() const noexcept { return cgb_ && key0_ == 0; }
    Cartridge cartridge_;
    Timers timers_;
    Ppu ppu_;
    Apu apu_;
    SerialPort serial_;
    std::unique_ptr<Sgb> sgb_;
    std::array<uint8_t, 0x4000> vram_{};
    std::array<uint8_t, 0x8000> wram_{};
    uint64_t dots_ = 0;
    uint16_t hdma_source_ = 0, hdma_dest_ = 0;
    uint8_t vram_bank_ = 0, wram_bank_ = 1, hdma_blocks_ = 0, key0_ = 0;
    bool cgb_ = false, double_speed_ = false, speed_armed_ = false, hdma_active_ = false, hdma_copying_ = false;
    std::array<uint8_t, 160> oam_{};
    std::array<uint8_t, 127> hram_{};
    std::array<uint8_t, 128> io_{};
    std::vector<uint8_t> boot_rom_;
    std::vector<RomPatch> rom_patches_;
    std::function<void(uint8_t)> serial_capture_;
    uint64_t m_cycles_ = 0;
    uint16_t dma_index_ = 160, serial_clock_ = 0;
    uint8_t dma_source_ = 0, serial_bits_ = 0, serial_sent_ = 0;
    uint8_t interrupt_flags_ = 0, interrupt_enable_ = 0, buttons_ = 0;
    bool boot_mapped_ = false;
};

} // namespace emugbds::ingb
