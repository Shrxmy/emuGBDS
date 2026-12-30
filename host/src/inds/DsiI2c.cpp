#include "emugbds/inds/DsiI2c.h"
#include "emugbds/core/StateStream.h"
namespace emugbds::inds {
void DsiI2c::Reset(bool warm) {
    if (!warm) {
        bptwl_.fill(0);
        bptwl_[0] = 0x33; // Retail DSi BPTWL revision.
        bptwl_[0x20] = 0x8F;
        bptwl_[0x40] = 0x1F;
        bptwl_[0x41] = 3;
    }
    camera_index_ = {};
    camera_standby_.fill(0x4029u); // In standby at power-on (bit 0 = standby, bit 14 = standby done)
    camera_pll_.fill(0x21F9u);     // GBATEK: MT9V113 PLL_CONTROL default
    data_ = control_ = device_ = index_bytes_ = index_ = 0;
    active_ = irq_ = false;
    reset_requested_ = false;
    transactions_ = 0;
}
void DsiI2c::WriteWord(uint32_t value, uint32_t mask) {
    if (mask & 0xFF) data_ = static_cast<uint8_t>(value);
    if (!(mask & 0xFF00)) return;
    control_ = static_cast<uint8_t>(value >> 8) & 0xF7;
    if (!(control_ & 0x80)) return;
    ++transactions_;
    const bool start = (control_ & 2) != 0, read = (control_ & 0x20) != 0;
    if (start) {
        device_ = data_ & 0xFE;
        active_ = device_ == 0x4A || device_ == 0x78 || device_ == 0x7A || device_ == 0xA0 || device_ == 0xE0;
        if (!(data_ & 1)) index_bytes_ = device_ == 0x4A ? 1 : 2;
    } else if (active_ && !(control_ & 4)) {
        if (device_ == 0x4A) {
            if (read) { data_ = bptwl_[index_++ & 0x7F]; }
            else if (index_bytes_) { index_ = data_ & 0x7F; --index_bytes_; }
            else {
                const unsigned reg = index_++ & 0x7F;
                if (reg != 0 && reg != 0x20) bptwl_[reg] = reg == 0x11 ? 0 : data_;
                if (reg == 0x11 && data_ == 1) reset_requested_ = true;
            }
        } else {
            const unsigned camera = device_ == 0x78 ? 0 : device_ == 0x7A ? 1 : device_ == 0xA0 ? 2 : 3;
            auto& index = camera_index_[camera];
            auto& standby = camera_standby_[camera];
            auto& pll = camera_pll_[camera];
            if (read) {
                // GBATEK DSi Aptina MT9V113 camera registers:
                // 0000h = chip ID (2280h), 0014h = PLL_CONTROL (bit15 = PLL lock),
                // 0018h = STANDBY_CONTROL (bit14 mirrors bit0),
                // 301Ah = UNDOC_CORE_301A (bit2 WakeupDone = opposite of 0018h.bit14).
                const uint16_t reg16 = (index & ~1u);
                uint16_t word = 0u;
                if (reg16 == 0x0000u) word = 0x2280u;
                else if (reg16 == 0x0014u) word = pll;
                else if (reg16 == 0x0018u) word = standby;
                else if (reg16 == 0x301Au) word = (standby & 0x4000u) ? 0x0000u : 0x0004u;
                data_ = (index & 1u) == 0u ? static_cast<uint8_t>(word >> 8) : static_cast<uint8_t>(word & 0xFFu);
                ++index;
            } else if (index_bytes_) {
                index = static_cast<uint16_t>((index << 8) | data_);
                --index_bytes_;
            } else {
                if (index == 0x0014u) {
                    pll = static_cast<uint16_t>((pll & 0x00FFu) | (uint16_t(data_) << 8));
                } else if (index == 0x0015u) {
                    pll = static_cast<uint16_t>((pll & 0x7F00u) | data_ | ((data_ & 2u) ? 0x8000u : 0u));
                } else if (index == 0x0018u) {
                    standby = static_cast<uint16_t>((standby & 0x00FFu) | (uint16_t(data_) << 8));
                } else if (index == 0x0019u) {
                    standby = static_cast<uint16_t>((standby & 0xBF00u) | data_ | ((data_ & 1u) ? 0x4000u : 0u));
                }
                ++index;
            }
        }
    }
    if (!read || start) control_ = (control_ & ~0x10) | (active_ ? 0x10 : 0);
    if (control_ & 1) active_ = false;
    irq_ |= (control_ & 0x40) != 0;
    control_ &= ~0x80;
}
bool DsiI2c::TakeIrq() noexcept { const bool irq = irq_; irq_ = false; return irq; }
void DsiI2c::SyncState(core::StateStream& s) {
    s.Tag("DI2C"); s.Value(bptwl_); s.Value(camera_index_); s.Value(camera_standby_); s.Value(camera_pll_);
    s.Value(data_); s.Value(control_); s.Value(device_); s.Value(index_bytes_); s.Value(index_);
    s.Value(active_); s.Value(irq_); s.Require(index_bytes_ <= 2);
    if (s.version() >= core::StateStream::kDsiWifiVersion) s.Value(reset_requested_);
    else if (s.loading()) reset_requested_ = false;
    s.Value(transactions_);
}
} // namespace emugbds::inds
