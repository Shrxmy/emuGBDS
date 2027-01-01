#include "emugbds/ingb/MemoryBus.h"
#include "emugbds/core/StateStream.h"

namespace emugbds::ingb {

void MemoryBus::Reset() {
    cartridge_.Reset(); timers_.Reset(); ppu_.Reset(); apu_.Reset(); serial_.Reset();
    dots_ = 0; vram_bank_ = 0; wram_bank_ = 1; key0_ = 0;
    double_speed_ = false; speed_armed_ = false; hdma_active_ = false; hdma_copying_ = false;
    hdma_source_ = 0; hdma_dest_ = 0; hdma_blocks_ = 0;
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

void MemoryBus::SetCgb(bool cgb, bool compatibility) noexcept {
    cgb_ = cgb; key0_ = compatibility ? 4 : 0; ppu_.SetCgb(cgb, compatibility);
}

bool MemoryBus::SwitchSpeed() noexcept {
    if (!cgb_ || !speed_armed_) { return false; }
    double_speed_ = !double_speed_; speed_armed_ = false; timers_.Write8(0xFF04, 0); return true;
}

size_t MemoryBus::WramOffset(uint16_t address) const noexcept {
    const unsigned offset = (address - 0xC000) & 0x1FFF;
    return offset < 0x1000 ? offset : wram_bank_ * 0x1000 + (offset & 0xFFF);
}

void MemoryBus::HdmaBlock() {
    hdma_copying_ = true;
    for (unsigned i = 0; i < 16; ++i) {
        vram_[vram_bank_ * 0x2000 + (hdma_dest_ & 0x1FFF)] = Read8(hdma_source_);
        ++hdma_source_; hdma_dest_ = (hdma_dest_ + 1) & 0x1FFF;
        // A block takes 32 PPU dots, in either CPU speed mode.
        if ((i & 1) != 0) { TickM(); if (double_speed_) { TickM(); } }
    }
    if (--hdma_blocks_ == 0) { hdma_active_ = false; }
    hdma_copying_ = false;
}

uint8_t MemoryBus::Joypad() const noexcept {
    uint8_t low = 15;
    const uint8_t player = sgb_ ? sgb_->player() : 0;
    // With no buttons selected a Super Game Boy shows whose turn it is. Only the first player has a gamepad here.
    if ((io_[0] & 0x30) == 0x30) { low = static_cast<uint8_t>(15 - player); }
    if ((io_[0] & 0x10) == 0 && player == 0) { low &= static_cast<uint8_t>(~buttons_); }
    if ((io_[0] & 0x20) == 0 && player == 0) { low &= static_cast<uint8_t>(~(buttons_ >> 4)); }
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
        const uint8_t original = cartridge_.Read8(address);
        // Check the mapped cartridge byte even when an earlier patch hit the same address.
        for (auto patch = rom_patches_.rbegin(); patch != rom_patches_.rend(); ++patch) {
            if (patch->address == address && (!patch->has_compare || patch->compare == original)) return patch->value;
        }
        return original;
    }
    if (address < 0xA000) { return vram_[vram_bank_ * 0x2000 + address - 0x8000]; }
    if (address < 0xC000) { return cartridge_.Read8(address); }
    if (address < 0xFE00) { return wram_[WramOffset(address)]; }
    if (address < 0xFEA0) { return oam_[address - 0xFE00]; }
    if (address < 0xFF00) { return 0xFF; }
    if (address == 0xFFFF) { return interrupt_enable_; }
    if (address >= 0xFF80) { return hram_[address - 0xFF80]; }
    if (address >= 0xFF10 && address <= 0xFF3F) { return apu_.Read8(address); }
    if (address >= 0xFF68 && address <= 0xFF6C) { return ppu_.Read8(address); }
    if (address == 0xFF4C) { return cgb_ ? key0_ | 0xFB : 0xFF; }
    if (address == 0xFF4D) { return cgb_ ? 0x7E | (double_speed_ ? 0x80 : 0) | (speed_armed_ ? 1 : 0) : 0xFF; }
    if (address == 0xFF4F) { return cgb_ ? 0xFE | vram_bank_ : 0xFF; }
    if (address == 0xFF70) { return cgb_ ? 0xF8 | wram_bank_ : 0xFF; }
    if (address >= 0xFF51 && address <= 0xFF55) {
        if (!cgb_ || address != 0xFF55) { return 0xFF; }
        return hdma_blocks_ == 0 ? 0xFF : (hdma_active_ ? 0 : 0x80) | (hdma_blocks_ - 1);
    }
    if (address >= 0xFF04 && address <= 0xFF07) { return timers_.Read8(address); }
    if (address >= 0xFF40 && address <= 0xFF4B && address != 0xFF46) { return ppu_.Read8(address); }
    if (address == 0xFF00) { return Joypad(); }
    if (address == 0xFF02) { return io_[2] | (color_mode() ? 0x7C : 0x7E); }
    if (address == 0xFF0F) { return interrupt_flags_ | 0xE0; }
    if (address == 0xFF50) { return boot_mapped_ ? 0xFE : 0xFF; }
    return io_[address & 127];
}

void MemoryBus::Write8(uint16_t address, uint8_t value) {
    if (address < 0x8000 || (address >= 0xA000 && address < 0xC000)) { cartridge_.Write8(address, value); return; }
    if (address < 0xA000) { vram_[vram_bank_ * 0x2000 + address - 0x8000] = value; return; }
    if (address < 0xFE00) { wram_[WramOffset(address)] = value; return; }
    if (address < 0xFEA0) { oam_[address - 0xFE00] = value; return; }
    if (address < 0xFF00) { return; }
    if (address == 0xFFFF) { interrupt_enable_ = value; return; }
    if (address >= 0xFF80) { hram_[address - 0xFF80] = value; return; }
    if (address >= 0xFF10 && address <= 0xFF3F) { apu_.Write8(address, value); return; }
    if (address >= 0xFF68 && address <= 0xFF6C) { interrupt_flags_ |= ppu_.Write8(address, value); return; }
    if (address == 0xFF4C) {
        if (cgb_ && boot_mapped_) { key0_ = value & 4; ppu_.SetCgb(true, key0_ != 0); }
        return;
    }
    if (address == 0xFF4D) { if (cgb_) { speed_armed_ = (value & 1) != 0; } return; }
    if (address == 0xFF4F) { if (cgb_) { vram_bank_ = value & 1; } return; }
    if (address == 0xFF70) { if (cgb_) { wram_bank_ = (value & 7) == 0 ? 1 : value & 7; } return; }
    if (address >= 0xFF51 && address <= 0xFF55) {
        if (!cgb_) { return; }
        if (address != 0xFF55 && hdma_active_) { return; }
        switch (address) {
        case 0xFF51: hdma_source_ = (value << 8) | (hdma_source_ & 0xF0); break;
        case 0xFF52: hdma_source_ = (hdma_source_ & 0xFF00) | (value & 0xF0); break;
        case 0xFF53: hdma_dest_ = ((value & 0x1F) << 8) | (hdma_dest_ & 0xF0); break;
        case 0xFF54: hdma_dest_ = (hdma_dest_ & 0x1F00) | (value & 0xF0); break;
        default:
            if (hdma_active_) { if ((value & 0x80) == 0) { hdma_active_ = false; } break; }
            hdma_blocks_ = (value & 0x7F) + 1;
            hdma_active_ = (value & 0x80) != 0;
            if (!hdma_active_ || !ppu_.enabled()) { while (hdma_blocks_ != 0) { HdmaBlock(); } }
            else if (ppu_.mode() == 0) { HdmaBlock(); }
            break;
        }
        return;
    }
    if (address >= 0xFF04 && address <= 0xFF07) { timers_.Write8(address, value); return; }
    if (address >= 0xFF40 && address <= 0xFF4B && address != 0xFF46) { interrupt_flags_ |= ppu_.Write8(address, value); return; }
    if (address == 0xFF0F) { interrupt_flags_ = value & 31; return; }
    if (address == 0xFF50) { if (value != 0) { boot_mapped_ = false; } return; }
    if (address == 0xFF00) {
        const auto old = Joypad();
        if (sgb_) { sgb_->WriteJoypad(io_[0], value); }
        io_[0] = value & 0x30;
        if ((old & ~Joypad() & 15) != 0) { RequestInterrupt(4); }
        return;
    }
    io_[address & 127] = value;
    if (address == 0xFF46) { dma_source_ = value; dma_index_ = 0; }
    if (address == 0xFF02) {
        io_[2] &= color_mode() ? 0x83 : 0x81; serial_clock_ = 0; serial_bits_ = 0; serial_sent_ = io_[1];
        if ((value & 0x81) == 0x81) { serial_.Start(io_[1]); } else { serial_.Cancel(); }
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

void MemoryBus::TickSerial(unsigned dots) {
    if (serial_.linked()) {
        if (const auto in = serial_.Tick(dots, io_[2], io_[1])) {
            io_[1] = *in; io_[2] &= 0x7F; RequestInterrupt(3);
        }
    }
    if ((io_[2] & 0x81) != 0x81 || ++serial_clock_ < ((io_[2] & 2) != 0 ? 4 : 128)) { return; }
    if (serial_bits_ == 7 && serial_.waiting()) { --serial_clock_; return; } // the last bit waits for the other console
    serial_clock_ = 0;
    io_[1] = static_cast<uint8_t>((io_[1] << 1) | 1);
    if (++serial_bits_ == 8) {
        io_[1] = serial_.TakeAnswer().value_or(io_[1]);
        io_[2] &= 0x7F; RequestInterrupt(3);
        if (serial_capture_) { serial_capture_(serial_sent_); }
    }
}

void MemoryBus::TickM() {
    ++m_cycles_;
    if (timers_.TickM()) { RequestInterrupt(2); }
    if (dma_active()) {
        oam_[dma_index_] = Read8(static_cast<uint16_t>((dma_source_ << 8) | dma_index_));
        ++dma_index_;
    }
    const unsigned dots = double_speed_ ? 2 : 4;
    TickSerial(dots);
    const auto old_mode = ppu_.mode();
    dots_ += dots;
    const uint8_t irq = ppu_.TickM(vram_, oam_, dots);
    interrupt_flags_ |= irq;
    if ((irq & 1) != 0 && sgb_) { sgb_->EndFrame(ppu_.frame()); }
    for (unsigned i = 0; i < dots; ++i) { apu_.TickDot(); }
    if (hdma_active_ && !hdma_copying_ && old_mode != 0 && ppu_.mode() == 0) { HdmaBlock(); }
}

void MemoryBus::SyncState(core::StateStream& s) {
    s.Tag("GBUS");
    s.Value(dots_); s.Value(vram_bank_); s.Value(wram_bank_); s.Value(key0_);
    s.Value(cgb_); s.Value(double_speed_); s.Value(speed_armed_); s.Value(hdma_active_);
    s.Value(hdma_source_); s.Value(hdma_dest_); s.Value(hdma_blocks_);
    s.Require(vram_bank_ < 2 && wram_bank_ >= 1 && wram_bank_ < 8 && hdma_dest_ < 0x2000 && hdma_blocks_ <= 128);
    apu_.SyncState(s);
    uint64_t identity = core::StateStream::BiosId(boot_rom_), expected = identity;
    s.Value(identity); s.Require(identity == expected);
    s.Value(vram_); s.Value(wram_); s.Value(oam_); s.Value(hram_); s.Value(io_);
    s.Value(m_cycles_); s.Value(dma_index_); s.Value(dma_source_);
    s.Value(serial_clock_); s.Value(serial_bits_); s.Value(serial_sent_);
    s.Value(interrupt_flags_); s.Value(interrupt_enable_); s.Value(buttons_); s.Value(boot_mapped_);
    s.Require(dma_index_ <= 160 && serial_clock_ < 128 && serial_bits_ <= 8);
    s.Require(!boot_mapped_ || !boot_rom_.empty());
    timers_.SyncState(s); ppu_.SyncState(s); cartridge_.SyncState(s);
    // A game in an older state started on a plain Game Boy, and goes on on one.
    bool sgb = sgb_ != nullptr;
    if (s.version() >= core::StateStream::kSgbVersion) { s.Tag("SGB_"); s.Value(sgb); } else { sgb = false; }
    s.Require(!sgb || (!cgb_ && cartridge_.header().sgb));
    if (s.loading()) { SetSgb(sgb && s.ok()); }
    if (sgb_) { sgb_->SyncState(s); }
    if (s.loading()) { serial_.Reset(); }
}

} // namespace emugbds::ingb
