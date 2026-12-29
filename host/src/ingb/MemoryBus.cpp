#include "emugbds/ingb/MemoryBus.h"
#include "emugbds/core/StateStream.h"

namespace emugbds::ingb {

void MemoryBus::Reset() {
    cartridge_.Reset(); timers_.Reset(); ppu_.Reset();
    vram_.fill(0); wram_.fill(0); oam_.fill(0); hram_.fill(0); io_.fill(0xFF);
    io_[0] = 0x30; io_[1] = 0; io_[2] = 0;
    m_cycles_ = 0; dma_index_ = 160; dma_source_ = 0;
    serial_clock_ = 0; serial_bits_ = 0; serial_sent_ = 0;
    interrupt_flags_ = 0; interrupt_enable_ = 0; buttons_ = 0;
    boot_mapped_ = !boot_rom_.empty();
}

bool MemoryBus::LoadBootRom(const std::vector<uint8_t>& bytes, std::string& error) {
    if (!bytes.empty() && bytes.size() != 256 && bytes.size() != 2304) {
        error = "GB boot ROM must be 256 or 2304 bytes"; return false;
    }
    boot_rom_ = bytes; boot_mapped_ = !bytes.empty(); return true;
}

uint8_t MemoryBus::Joypad() const noexcept {
    uint8_t low = 15;
    if ((io_[0] & 0x10) == 0) { low &= static_cast<uint8_t>(~buttons_); }
    if ((io_[0] & 0x20) == 0) { low &= static_cast<uint8_t>(~(buttons_ >> 4)); }
    return static_cast<uint8_t>(0xC0 | (io_[0] & 0x30) | (low & 15));
}

void MemoryBus::SetButtons(uint8_t pressed) noexcept {
    const auto old = Joypad(); buttons_ = pressed;
    if ((old & ~Joypad() & 15) != 0) { RequestInterrupt(4); }
}

uint8_t MemoryBus::Read8(uint16_t address) const noexcept {
    if (address < 0x8000) {
        if (boot_mapped_ && (address < 0x100 || (boot_rom_.size() == 2304 && address >= 0x200 && address < 0x900))) {
            return boot_rom_[address];
        }
        return cartridge_.Read8(address);
    }
    if (address < 0xA000) { return vram_[address - 0x8000]; }
    if (address < 0xC000) { return cartridge_.Read8(address); }
    if (address < 0xFE00) { return wram_[(address - 0xC000) & 0x1FFF]; }
    if (address < 0xFEA0) { return oam_[address - 0xFE00]; }
    if (address < 0xFF00) { return 0xFF; }
    if (address == 0xFFFF) { return interrupt_enable_; }
    if (address >= 0xFF80) { return hram_[address - 0xFF80]; }
    if (address >= 0xFF04 && address <= 0xFF07) { return timers_.Read8(address); }
    if (address >= 0xFF40 && address <= 0xFF4B && address != 0xFF46) { return ppu_.Read8(address); }
    if (address == 0xFF00) { return Joypad(); }
    if (address == 0xFF02) { return io_[2] | 0x7E; }
    if (address == 0xFF0F) { return interrupt_flags_ | 0xE0; }
    if (address == 0xFF50) { return boot_mapped_ ? 0xFE : 0xFF; }
    return io_[address & 127];
}

void MemoryBus::Write8(uint16_t address, uint8_t value) {
    if (address < 0x8000 || (address >= 0xA000 && address < 0xC000)) { cartridge_.Write8(address, value); return; }
    if (address < 0xA000) { vram_[address - 0x8000] = value; return; }
    if (address < 0xFE00) { wram_[(address - 0xC000) & 0x1FFF] = value; return; }
    if (address < 0xFEA0) { oam_[address - 0xFE00] = value; return; }
    if (address < 0xFF00) { return; }
    if (address == 0xFFFF) { interrupt_enable_ = value; return; }
    if (address >= 0xFF80) { hram_[address - 0xFF80] = value; return; }
    if (address >= 0xFF04 && address <= 0xFF07) { timers_.Write8(address, value); return; }
    if (address >= 0xFF40 && address <= 0xFF4B && address != 0xFF46) { interrupt_flags_ |= ppu_.Write8(address, value); return; }
    if (address == 0xFF0F) { interrupt_flags_ = value & 31; return; }
    if (address == 0xFF50) { if (value != 0) { boot_mapped_ = false; } return; }
    if (address == 0xFF00) {
        const auto old = Joypad(); io_[0] = value & 0x30;
        if ((old & ~Joypad() & 15) != 0) { RequestInterrupt(4); }
        return;
    }
    io_[address & 127] = value;
    if (address == 0xFF46) { dma_source_ = value; dma_index_ = 0; }
    if (address == 0xFF02) {
        io_[2] &= 0x81; serial_clock_ = 0; serial_bits_ = 0; serial_sent_ = io_[1];
    }
}

uint8_t MemoryBus::CpuRead8(uint16_t address) {
    // OAM DMA ties up the external/VRAM bus, leaving I/O registers, HRAM and IE reachable.
    const bool blocked = dma_active() && address < 0xFF00;
    TickM();
    return blocked ? 0xFF : Read8(address);
}

void MemoryBus::CpuWrite8(uint16_t address, uint8_t value) {
    const bool blocked = dma_active() && address < 0xFF00;
    TickM();
    if (!blocked) { Write8(address, value); }
}

void MemoryBus::TickM() {
    ++m_cycles_;
    if (timers_.TickM()) { RequestInterrupt(2); }
    if (dma_active()) {
        oam_[dma_index_] = Read8(static_cast<uint16_t>((dma_source_ << 8) | dma_index_));
        ++dma_index_;
    }
    if ((io_[2] & 0x81) == 0x81 && ++serial_clock_ == 128) {
        serial_clock_ = 0;
        io_[1] = static_cast<uint8_t>((io_[1] << 1) | 1);
        if (++serial_bits_ == 8) {
            io_[2] &= 0x7F; RequestInterrupt(3);
            if (serial_capture_) { serial_capture_(serial_sent_); }
        }
    }
    interrupt_flags_ |= ppu_.TickM(vram_, oam_);
}

void MemoryBus::SyncState(core::StateStream& s) {
    s.Tag("GBUS");
    uint64_t identity = core::StateStream::BiosId(boot_rom_), expected = identity;
    s.Value(identity); s.Require(identity == expected);
    s.Value(vram_); s.Value(wram_); s.Value(oam_); s.Value(hram_); s.Value(io_);
    s.Value(m_cycles_); s.Value(dma_index_); s.Value(dma_source_);
    s.Value(serial_clock_); s.Value(serial_bits_); s.Value(serial_sent_);
    s.Value(interrupt_flags_); s.Value(interrupt_enable_); s.Value(buttons_); s.Value(boot_mapped_);
    s.Require(dma_index_ <= 160 && serial_clock_ < 128 && serial_bits_ <= 8);
    s.Require(!boot_mapped_ || !boot_rom_.empty());
    timers_.SyncState(s); ppu_.SyncState(s); cartridge_.SyncState(s);
}

} // namespace emugbds::ingb
