#include "emugbds/inds/DsiSdMmc.h"
#include "emugbds/inds/DsiNand.h"
#include "emugbds/inds/DsiSdCard.h"
#include "emugbds/inds/DsiWifiSdio.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>

namespace emugbds::inds {
namespace {
constexpr uint32_t kIrqs = 0x8B7F031D;
constexpr uint32_t kRead = 1u << 24, kWrite = 1u << 25;
}
std::array<uint8_t, 16> DsiSdMmc::CardSpecificData(uint32_t sectors) {
    // MMC 4.x, 512-byte read/write blocks and a capacity derived from the image.
    std::array<uint8_t, 16> csd{};
    auto bits = [&](unsigned low, unsigned width, uint32_t value) {
        for (unsigned i = 0; i < width; ++i) if (value & (1u << i)) csd[(low + i) / 8] |= 1u << ((low + i) & 7);
    };
    bits(126, 2, 1); bits(122, 4, 4); bits(112, 8, 0x26); bits(104, 8, 0x32);
    bits(96, 8, 0x32); bits(84, 12, 0x5B5); bits(80, 4, 9);
    bits(62, 12, std::min(4095u, sectors / 128 - (sectors >= 128 ? 1 : 0)));
    bits(47, 3, 5); bits(22, 4, 9);
    return csd;
}
void DsiSdMmc::Reset() {
    regs_ = {}; fifo_ = {}; ext_csd_ = {};
    regs_[2 / 2] = 0x200;
    regs_[0x26 / 2] = regs_[0x104 / 2] = 512;
    regs_[0x28 / 2] = 0x40EE;
    regs_[0xD8 / 2] = 0x1010;
    regs_[0xE0 / 2] = 7;
    regs_[0xE2 / 2] = 9;
    regs_[0x40 / 2] = 0x3F; regs_[0x42 / 2] = 0x2A;
    regs_[0x38 / 2] = 0x0007; // SDIO card IRQ masked on reset
    regs_[0xB2 / 2] = 0xFFFF; regs_[0xBA / 2] = 512;
    flags_ = 0; mask_ = kIrqs;
    remaining_ = sector_ = position_ = card_state_ = rca_ = prefilled_ = 0;
    length_ = 512;
    writing_ = memory_ = app_ = sector_addressing_ = irq_ = irq_line_ = read_ready_ = write_ready_ = false;
    sdio_transfer_ = sdio_inc_ = card_irq_ = card_irq_line_ = false;
    sdio_func_ = sdio_addr_ = 0;
    sectors_read_ = 0;
    other_state_ = other_rca_ = 0;
    other_app_ = other_addressing_ = transfer_sd_ = sd_wide_ = false;
    card_present_ = !wifi_ && sd_ && sd_->sector_count();
    if (card_present_) flags_ |= 1u << 4;
    ext_csd_[192] = 3; // MMC 4.3, 26 MHz, ordinary user area.
    ext_csd_[194] = 2; ext_csd_[196] = 1;
}
bool DsiSdMmc::Data32() const noexcept { return (regs_[0xD8 / 2] & regs_[0x100 / 2] & 2) != 0; }
void DsiSdMmc::PrepareDirectBoot() {
    if (!(regs_[1] & 1)) {
        std::swap(card_state_, other_state_); std::swap(rca_, other_rca_);
        std::swap(app_, other_app_); std::swap(sector_addressing_, other_addressing_);
    }
    rca_ = 1; card_state_ = 4;
    regs_[2 / 2] = 0x201; // internal eMMC port
    regs_[0x24 / 2] = 0x100;
    regs_[0x28 / 2] = 0x40E0;
}
uint32_t DsiSdMmc::Status() const noexcept {
    // Slot switches are physical inputs even while the command mux selects eMMC.
    const uint32_t detect = !wifi_ && sd_ && sd_->sector_count() ? 0xA0u : 0;
    return flags_ | 0x20800400u | detect;
}
uint32_t DsiSdMmc::CardStatus() const noexcept { return 0x100u | (card_state_ << 9); }
void DsiSdMmc::RefreshCardIrq() noexcept {
    const bool present = !wifi_ && sd_ && sd_->sector_count();
    if (present != card_present_) {
        flags_ |= present ? (1u << 4) : (1u << 3);
        card_present_ = present;
    }
    if (wifi_) {
        const bool pending = wifi_->IrqPending();
        if (pending && !card_irq_line_) card_irq_ = true; // raw DATA1 pin (IF2.11)
        card_irq_line_ = pending;
        if (pending && (regs_[0x34 / 2] & 1u)) regs_[0x36 / 2] |= 1u;
        else regs_[0x36 / 2] &= ~1u;
    }
    // Card interrupts enabled through TMIO share its controller IRQ (IF2.10).
    const bool line = (flags_ & ~mask_ & kIrqs) != 0 ||
        (wifi_ && (regs_[0x36 / 2] & ~regs_[0x38 / 2] & 1u));
    if (line && !irq_line_) irq_ = true;
    irq_line_ = line;
}
void DsiSdMmc::UpdateIrq() {
    const uint32_t ctl = regs_[0x100 / 2];
    const bool read = Data32() && ((remaining_ && !writing_ && position_ == 0) || prefilled_ == length_);
    const bool write = Data32() && (!remaining_ || writing_) && position_ == 0 && prefilled_ == 0;
    // Unlike STATUS/MASK, enabling an already pending DATA32 flag produces no edge.
    if ((read && !read_ready_ && (ctl & 0x800)) || (write && !write_ready_ && (ctl & 0x1000))) irq_ = true;
    read_ready_ = read;
    write_ready_ = write;
    RefreshCardIrq();
}
void DsiSdMmc::Response(uint32_t response) {
    for (unsigned i = 7; i >= 2; --i) regs_[0xC / 2 + i] = regs_[0xC / 2 + i - 2];
    regs_[0xC / 2] = static_cast<uint16_t>(response);
    regs_[0xE / 2] = static_cast<uint16_t>(response >> 16);
    flags_ |= 1;
}
void DsiSdMmc::LongResponse(const std::array<uint8_t, 16>& response) {
    // CID/CSD bytes include their wire CRC; TMIO drops that byte and pads at the top.
    for (unsigned i = 0; i < 8; ++i) {
        const unsigned byte = i * 2 + 1;
        regs_[0xC / 2 + i] = response[byte] | (byte < 15 ? uint16_t(response[byte + 1]) << 8 : 0);
    }
    flags_ |= 1;
}
void DsiSdMmc::Fail(uint32_t status) {
    flags_ |= status;
    remaining_ = 0;
    flags_ &= ~(kRead | kWrite);
    UpdateIrq();
}
void DsiSdMmc::BeginData(DsiNand* nand, bool write, uint32_t count, bool memory) {
    nand_ = nand;
    sdio_transfer_ = false;
    writing_ = write; memory_ = memory;
    remaining_ = count; position_ = 0;
    length_ = std::min<uint32_t>(512, regs_[0x26 / 2]);
    if (!length_) { Fail(1u << 19); return; }
    if (memory) {
        transfer_sd_ = !(regs_[1] & 1);
        const uint32_t capacity = transfer_sd_ ? (sd_ ? sd_->sector_count() : 0) : (nand ? nand->sector_count() : 0);
        // The current NAND backend exposes ordinary 512-byte sectors only.
        if (length_ != 512) { Fail(1u << 19); return; }
        if (!capacity || sector_ >= capacity || (count && count > capacity - sector_)) {
            Fail(1u << 19); return;
        }
        if (!write) {
            if (!ReadSector()) { Fail(1u << 19); return; }
            ++sectors_read_;
        }
    }
    if (write) position_ = std::min(prefilled_, length_);
    prefilled_ = 0;
    if (remaining_) {
        card_state_ = write ? 6 : 5;
        flags_ |= write ? kWrite : kRead;
        if (write && position_ == length_) NextBlock();
    }
}
void DsiSdMmc::BeginSdioData(bool write, uint32_t blocks, uint32_t block_len) {
    sdio_transfer_ = true;
    writing_ = write; memory_ = false;
    remaining_ = blocks; position_ = 0;
    length_ = std::min<uint32_t>(512u, block_len);
    if (!length_ || !wifi_) { Fail(1u << 19); return; }
    if (!write) {
        wifi_->ReadBlock(sdio_func_, sdio_addr_, sdio_inc_, fifo_.data(), length_);
        if (sdio_inc_) sdio_addr_ += length_;
    } else {
        position_ = std::min(prefilled_, length_);
    }
    prefilled_ = 0;
    if (remaining_) {
        card_state_ = write ? 6 : 5;
        flags_ |= write ? kWrite : kRead;
        if (write && position_ == length_) NextBlock();
    }
}
void DsiSdMmc::NextBlock() {
    if (!remaining_) return;
    if (writing_) {
        if (sdio_transfer_) {
            if (!wifi_) { Fail(1u << 19); return; }
            wifi_->WriteBlock(sdio_func_, sdio_addr_, sdio_inc_, fifo_.data(), length_);
            if (sdio_inc_) sdio_addr_ += length_;
        } else if (memory_ && !WriteSector()) {
            Fail(1u << 19); return;
        }
    }
    position_ = 0;
    if (!sdio_transfer_) ++sector_;
    --remaining_;
    auto& progress = regs_[0x108 / 2];
    if (Data32() && progress > 1) --progress;
    flags_ &= ~(kRead | kWrite);
    UpdateIrq();
    if (!remaining_) {
        flags_ |= 4;
        if (memory_ && transfer_sd_ != !(regs_[1] & 1)) other_state_ = 4;
        else card_state_ = 4;
    } else {
        if (!writing_) {
            if (sdio_transfer_) {
                if (!wifi_) { Fail(1u << 19); return; }
                wifi_->ReadBlock(sdio_func_, sdio_addr_, sdio_inc_, fifo_.data(), length_);
                if (sdio_inc_) sdio_addr_ += length_;
            } else if (memory_) {
                if (!ReadSector()) { Fail(1u << 19); return; }
                ++sectors_read_;
            }
        }
        flags_ |= writing_ ? kWrite : kRead;
    }
    UpdateIrq();
}
uint32_t DsiSdMmc::ReadData(unsigned bytes) {
    if (!remaining_ || writing_) return 0;
    uint32_t value = 0;
    for (unsigned i = 0; i < bytes && position_ < length_; ++i) value |= uint32_t(fifo_[position_++]) << (i * 8);
    if (position_ >= length_) NextBlock();
    UpdateIrq();
    return value;
}
void DsiSdMmc::WriteData(uint32_t value, unsigned bytes) {
    if (!remaining_) {
        // Firmware may fill the first DATA32 block before issuing CMD24/25.
        if (Data32()) {
            for (unsigned i = 0; i < bytes && prefilled_ < fifo_.size(); ++i)
                fifo_[prefilled_++] = static_cast<uint8_t>(value >> (i * 8));
            UpdateIrq();
        }
        return;
    }
    if (!writing_) return;
    for (unsigned i = 0; i < bytes && position_ < length_; ++i) fifo_[position_++] = static_cast<uint8_t>(value >> (i * 8));
    if (position_ >= length_) NextBlock();
    UpdateIrq();
}
void DsiSdMmc::SdioCommand() {
    const unsigned cmd = regs_[0] & 63;
    const uint32_t arg = regs_[2] | (uint32_t(regs_[3]) << 16);
    app_ = false;
    flags_ &= ~(0x807F0001u);
    regs_[0x2C / 2] = 0x2000; regs_[0x2E / 2] = 0;
    if ((regs_[1] & 1) != 0 || !wifi_) { // Atheros Wi-Fi sits on SDIO port 0.
        regs_[0x2E / 2] = 1;
        Fail(1u << 22); return;
    }
    switch (cmd) {
    case 0:
        remaining_ = 0; card_state_ = 0; rca_ = 0;
        flags_ &= ~(kRead | kWrite); flags_ |= 1; break;
    case 3:
        rca_ = 1; card_state_ = 3;
        Response(rca_ << 16); break;
    case 5: // IO_SEND_OP_COND -> R4: ready(bit31), 1 I/O function(bits30-28=1), OCR 0xFF8000.
        card_state_ = 1;
        Response(0x90FF8000u); break;
    case 7:
        card_state_ = (arg >> 16) == rca_ ? 4 : 3;
        Response(0x00001E00u); break;
    case 52: { // IO_RW_DIRECT (R5)
        const bool write = (arg & (1u << 31)) != 0;
        const uint32_t func = (arg >> 28) & 7u;
        const uint32_t addr = (arg >> 9) & 0x1FFFFu;
        uint8_t val = static_cast<uint8_t>(arg & 0xFFu);
        if (write) {
            wifi_->WriteByte(func, addr, val);
            if (arg & (1u << 27)) val = wifi_->ReadByte(func, addr); // RAW
        } else {
            val = wifi_->ReadByte(func, addr);
        }
        Response(0x1000u | val); break;
    }
    case 53: { // IO_RW_EXTENDED (R5 + data phase)
        const bool write = (arg & (1u << 31)) != 0;
        sdio_func_ = (arg >> 28) & 7u;
        const bool block_mode = (arg & (1u << 27)) != 0;
        sdio_inc_ = (arg & (1u << 26)) != 0;
        sdio_addr_ = (arg >> 9) & 0x1FFFFu;
        const uint32_t count = arg & 0x1FFu;
        const uint32_t blocks = block_mode ? (count ? count : regs_[5]) : 1u;
        const uint32_t blen = block_mode ? std::min<uint32_t>(512u, regs_[0x26 / 2]) : (count ? count : 512u);
        Response(0x1000u);
        BeginSdioData(write, blocks, blen); break;
    }
    default:
        regs_[0x2E / 2] = 1;
        Fail(1u << 22); break;
    }
    UpdateIrq();
}
bool DsiSdMmc::ReadSector() {
    return transfer_sd_ ? sd_ && sd_->ReadSectors(sector_, 1, fifo_.data()) :
        nand_ && nand_->ReadSectors(sector_, 1, fifo_.data());
}
bool DsiSdMmc::WriteSector() {
    return transfer_sd_ ? sd_ && sd_->WriteSectors(sector_, 1, fifo_.data()) :
        nand_ && nand_->WriteSectors(sector_, 1, fifo_.data());
}
void DsiSdMmc::SdCommand() {
    const unsigned cmd = regs_[0] & 63;
    const uint32_t arg = regs_[2] | (uint32_t(regs_[3]) << 16);
    const bool application = app_ || (regs_[0] & 0xC0) == 0x40; app_ = false;
    flags_ &= ~0x807F0001u;
    regs_[0x2C / 2] = 0x2000; regs_[0x2E / 2] = 0;
    if (!sd_ || !sd_->sector_count()) {
        regs_[0x2E / 2] = 1; Fail(1u << 22); return;
    }
    if (application) {
        switch (cmd) {
        case 6: sd_wide_ = arg == 2; Response(CardStatus()); break;
        case 42: Response(CardStatus()); break;
        case 13: // SD Status is a 64-byte data block, distinct from CMD13's R1 status.
            fifo_ = {}; fifo_[0] = sd_wide_ ? 0x80 : 0;
            fifo_[10] = 0x10; fifo_[12] = 1; fifo_[13] = 4; // 16 KiB allocation/erase unit, 1 s timeout.
            Response(CardStatus()); BeginData(nand_, false, 1, false); length_ = 64; break;
        case 41: sector_addressing_ = true; card_state_ = 1; Response(0xC0FF8000); break;
        case 51:
            fifo_ = {}; fifo_[0] = 2; fifo_[1] = 5; // SCR: SD 2.0, 1/4-bit buses, network byte order.
            Response(CardStatus()); BeginData(nand_, false, 1, false); length_ = 8; break;
        default: Response(CardStatus() | (1u << 22)); break;
        }
        UpdateIrq(); return;
    }
    switch (cmd) {
    case 0:
        remaining_ = 0; card_state_ = rca_ = prefilled_ = 0; sector_addressing_ = sd_wide_ = false;
        flags_ &= ~(kRead | kWrite); flags_ |= 1; break;
    case 8: Response(arg & 0xFFF); break;
    case 2: case 10: {
        // Synthetic identity, stored least-significant byte first like the MMC wire register.
        const std::array<uint8_t, 16> cid{1, 1, 0x01, 0x1A, 0, 0, 0, 1, 0x10, 'D', 'S', 'B', 'G', 'E', 'E', 0xEE};
        LongResponse(cid); if (cmd == 2) card_state_ = 2; break;
    }
    case 3: rca_ = 1; card_state_ = 3; Response((rca_ << 16) | CardStatus()); break;
    case 9: {
        std::array<uint8_t, 16> csd{};
        auto bits = [&](unsigned low, unsigned width, uint32_t v) {
            for (unsigned i = 0; i < width; ++i) if (v & (1u << i)) csd[(low + i) / 8] |= 1u << ((low + i) & 7);
        };
        bits(126, 2, 1); bits(112, 8, 0x0E); bits(96, 8, 0x32);
        bits(84, 12, 0x5B5); bits(80, 4, 9);
        bits(48, 22, sd_->sector_count() / 1024 - 1);
        bits(46, 1, 1); bits(39, 7, 127); bits(26, 3, 2); bits(22, 4, 9);
        LongResponse(csd); break;
    }
    case 7: card_state_ = (arg >> 16) == rca_ ? 4 : 3; Response(CardStatus()); break;
    case 12: remaining_ = 0; flags_ &= ~(kRead | kWrite); flags_ |= 4; card_state_ = 4; Response(CardStatus()); break;
    case 13: Response(CardStatus()); break;
    case 16: Response(CardStatus() | (arg == 512 ? 0 : (1u << 29))); break;
    case 17: case 18: case 24: case 25: {
        sector_ = arg; // SDHC commands always address 512-byte blocks.
        const bool multi = cmd == 18 || cmd == 25;
        const uint32_t count = multi ? ((regs_[4] & 0x100) ? regs_[5] : sd_->sector_count() - std::min(sector_, sd_->sector_count())) : 1;
        Response(CardStatus()); BeginData(nand_, cmd == 24 || cmd == 25, count); break;
    }
    case 55: app_ = true; Response(CardStatus() | (1u << 5)); break;
    default: Response(CardStatus() | (1u << 22)); break;
    }
    UpdateIrq();
}
void DsiSdMmc::Command(DsiNand* nand) {
    if (wifi_) { SdioCommand(); return; }
    if (!(regs_[1] & 1)) { SdCommand(); return; }
    const unsigned cmd = regs_[0] & 63;
    const uint32_t arg = regs_[2] | (uint32_t(regs_[3]) << 16);
    const bool application = app_;
    app_ = false;
    flags_ &= ~(0x807F0001u);
    regs_[0x2C / 2] = 0x2000; regs_[0x2E / 2] = 0;
    if (!(regs_[1] & 1) || !nand || !nand->sector_count()) {
        regs_[0x2E / 2] = 1;
        Fail(1u << 22); return;
    }
    if (application) {
        switch (cmd) {
        case 6: Response(CardStatus()); break;
        case 41: Response(0x80FF8000); card_state_ = 1; break;
        case 51:
            fifo_ = {}; fifo_[0] = 2; fifo_[1] = 5;
            Response(CardStatus()); BeginData(nand, false, 1, false); length_ = 8; break;
        default: Response(CardStatus() | (1u << 22)); break;
        }
        UpdateIrq(); return;
    }
    switch (cmd) {
    case 0:
        remaining_ = 0; card_state_ = 0; rca_ = 0; sector_addressing_ = false;
        flags_ &= ~(kRead | kWrite); flags_ |= 1; break;
    case 1:
        sector_addressing_ = (arg & 0x40000000) != 0;
        Response(0x80FF8000 | (sector_addressing_ ? 0x40000000 : 0)); card_state_ = 1; break;
    case 2: case 10: {
        // The image footer already contains the 120-bit TMIO representation,
        // padded at the high end, rather than a CID including the wire CRC.
        std::array<uint8_t, 16> wire{};
        if (nand->identity()) std::copy_n(nand->identity()->cid.begin(), 15, wire.begin() + 1);
        LongResponse(wire);
        card_state_ = 2; break;
    }
    case 3: rca_ = arg >> 16; card_state_ = 3; Response(CardStatus()); break;
    case 6: {
        const unsigned index = (arg >> 16) & 255, value = (arg >> 8) & 255;
        if (((arg >> 24) & 3) == 3) ext_csd_[index] = static_cast<uint8_t>(value);
        else if (((arg >> 24) & 3) == 1) ext_csd_[index] |= static_cast<uint8_t>(value);
        else if (((arg >> 24) & 3) == 2) ext_csd_[index] &= static_cast<uint8_t>(~value);
        Response(CardStatus()); break;
    }
    case 7: card_state_ = (arg >> 16) == rca_ ? 4 : 3; Response(CardStatus()); break;
    case 8:
        // Manual CMD8 without a data phase is the SD SEND_IF_COND probe.
        // The attached device is MMC: it must not answer with an EXT_CSD
        // transfer, or generic initialization incorrectly chooses the SD path.
        if ((regs_[0] & 0x700) && !(regs_[0] & 0x800)) { Fail(1u << 22); break; }
        for (unsigned i = 0; i < 4; ++i) ext_csd_[212 + i] = static_cast<uint8_t>(nand->sector_count() >> (i * 8));
        fifo_ = ext_csd_; Response(CardStatus()); BeginData(nand, false, 1, false); length_ = 512; break;
    case 9: {
        const auto csd = CardSpecificData(nand->sector_count());
        LongResponse(csd); break;
    }
    case 12: remaining_ = 0; flags_ &= ~(kRead | kWrite); flags_ |= 4; card_state_ = 4; Response(CardStatus()); break;
    case 13: Response(CardStatus()); break;
    case 16: Response(CardStatus() | (arg == 512 ? 0 : (1u << 29))); break;
    case 17: case 18: case 24: case 25: {
        sector_ = sector_addressing_ ? arg : arg / 512;
        if (!sector_addressing_ && (arg & 511)) { Response(CardStatus() | (1u << 30)); break; }
        const bool multi = cmd == 18 || cmd == 25;
        const uint32_t count = multi ? ((regs_[4] & 0x100) ? regs_[5] : nand->sector_count() - std::min(sector_, nand->sector_count())) : 1;
        Response(CardStatus());
        BeginData(nand, cmd == 24 || cmd == 25, count); break;
    }
    case 55:
        // eMMC does not implement the SD APP_CMD prefix.
        app_ = false; Response(CardStatus() | (1u << 22)); break;
    default: Response(CardStatus() | (1u << 22)); break;
    }
    UpdateIrq();
}

uint32_t DsiSdMmc::ReadWord(uint32_t offset, uint32_t mask) {
    if (offset == 0x1C) { RefreshCardIrq(); return Status(); }
    if (offset == 0x20) return mask_;
    if (offset == 0x30) return mask & 0xFFFF ? ReadData(2) : 0;
    if (offset == 0x34) {
        RefreshCardIrq();
        return regs_[0x34 / 2] | (uint32_t(regs_[0x36 / 2]) << 16);
    }
    if (offset == 0x10C) return ReadData(4);
    if (offset == 0x100) {
        uint32_t value = regs_[offset / 2] & 0x1802;
        if (Data32()) {
            if (remaining_ && !writing_ && position_ == 0) value |= 0x100;
            if (remaining_ && !writing_) value |= 0x200;
            if ((writing_ && position_ != 0) || prefilled_ != 0) value |= 0x200;
            if (prefilled_ == length_) value |= 0x100;
        }
        return value;
    }
    if (offset == 0xF8) return 0x70004;
    if (offset == 0xFC) return regs_[offset / 2] | 0x240024;
    return regs_[offset / 2] | (uint32_t(regs_[offset / 2 + 1]) << 16);
}
void DsiSdMmc::WriteWord(uint32_t offset, uint32_t value, uint32_t mask, DsiNand* nand) {
    if (offset == 0x1C) { flags_ &= value | ~mask; UpdateIrq(); return; }
    if (offset == 0x20) { mask_ = ((mask_ & ~mask) | (value & mask)) & kIrqs; UpdateIrq(); return; }
    if (offset == 0x30) { if (mask & 0xFFFF) WriteData(value, 2); return; }
    if (offset == 0x10C) { WriteData(value, 4); return; }
    for (unsigned lane = 0; lane < 2; ++lane) {
        const unsigned address = offset + lane * 2;
        const uint16_t bits = static_cast<uint16_t>(mask >> (lane * 16));
        const uint16_t data = static_cast<uint16_t>(value >> (lane * 16));
        auto& reg = regs_[address / 2];
        if (!bits || (address >= 0xC && address <= 0x1A) || address == 0xF6 || address == 0x2C || address == 0x2E) continue;
        if (address == 2 && !wifi_ && ((reg ^ data) & bits & 1)) {
            std::swap(card_state_, other_state_); std::swap(rca_, other_rca_);
            std::swap(app_, other_app_); std::swap(sector_addressing_, other_addressing_);
        }
        reg = (reg & ~bits) | (data & bits);
        switch (address) {
        case 2: reg = 0x200 | (reg & 15); break;
        case 8: reg &= 0x101; break;
        case 0x24: reg &= 0x7FF; break;
        case 0x26: reg = std::min(512, reg & 0x3FF); break;
        case 0x28: reg = 0x4000 | (reg & 0x80FF); break;
        case 0xD8: reg = 0x1010 | (reg & 0x22); break;
        case 0xE0:
            if (!(reg & 1)) {
                remaining_ = flags_ = 0; position_ = 0;
                std::fill_n(regs_.begin() + 6, 8, 0);
                regs_[4] = 0; regs_[0x24 / 2] &= ~0x500; regs_[0x28 / 2] = 0x40EE;
            }
            reg = 6 | (reg & 1); break;
        case 0x100:
            if (data & bits & 0x400) { prefilled_ = 0; position_ = 0; }
            reg &= 0x1802; break;
        case 0x104: reg &= 0x3FF; break;
        default: break;
        }
    }
    if (offset == 0 && (mask & 0xFFFF)) Command(nand);
    UpdateIrq();
}
bool DsiSdMmc::DmaRequest() const noexcept {
    // DMA may consume a sector in smaller logical blocks (e.g. AES's 16
    // words). RX32RDY reports a full FIFO edge, not the DMA data-available level.
    // Between commands the FIFO requests nothing, whatever the last transfer was: the DSi firmware arms the channel
    // first, then writes block 0 with the CPU, then sends CMD25 and leaves only the later blocks to the DMA.
    return Data32() && remaining_ && position_ < length_;
}
bool DsiSdMmc::TakeIrq() noexcept { const bool irq = irq_; irq_ = false; return irq; }
bool DsiSdMmc::TakeCardIrq() noexcept { const bool irq = card_irq_; card_irq_ = false; return irq; }
void DsiSdMmc::SyncState(core::StateStream& s) {
    s.Tag("DMMC"); s.Value(regs_); s.Value(fifo_); s.Value(ext_csd_);
    s.Value(flags_); s.Value(mask_); s.Value(remaining_); s.Value(sector_);
    s.Value(position_); s.Value(length_); s.Value(card_state_); s.Value(rca_); s.Value(prefilled_);
    s.Value(writing_); s.Value(memory_); s.Value(app_); s.Value(sector_addressing_);
    s.Value(irq_); s.Value(irq_line_); s.Value(read_ready_); s.Value(write_ready_);
    if (s.version() >= core::StateStream::kDsiWifiVersion) {
        s.Value(sdio_transfer_); s.Value(sdio_inc_); s.Value(card_irq_); s.Value(card_irq_line_);
        s.Value(sdio_func_); s.Value(sdio_addr_);
    } else if (s.loading()) {
        sdio_transfer_ = sdio_inc_ = card_irq_ = card_irq_line_ = false;
        sdio_func_ = sdio_addr_ = 0;
    }
    s.Value(sectors_read_);
    if (s.version() >= core::StateStream::kDsiSdVersion) {
        s.Value(other_state_); s.Value(other_rca_); s.Value(other_app_); s.Value(other_addressing_); s.Value(transfer_sd_); s.Value(card_present_); s.Value(sd_wide_);
        s.Require(other_state_ <= 8);
    } else if (s.loading()) {
        card_present_ = !wifi_ && sd_ && sd_->sector_count();
        other_state_ = other_rca_ = 0; other_app_ = other_addressing_ = transfer_sd_ = sd_wide_ = false;
    }
    s.Require(length_ <= 512 && position_ <= length_ && card_state_ <= 8 && prefilled_ <= 512);
}
} // namespace emugbds::inds
