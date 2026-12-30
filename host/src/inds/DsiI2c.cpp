#include "emugbds/inds/DsiI2c.h"
#include "emugbds/core/StateStream.h"
namespace emugbds::inds {
void DsiI2c::Reset() {
    bptwl_.fill(0);
    bptwl_[0] = 0x33; // Retail DSi BPTWL revision.
    bptwl_[0x20] = 0x8F;
    bptwl_[0x40] = 0x1F;
    bptwl_[0x41] = 3;
    camera_index_ = {};
    data_ = control_ = device_ = index_bytes_ = index_ = 0;
    active_ = irq_ = false;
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
            }
        } else {
            const unsigned camera = device_ == 0x78 ? 0 : device_ == 0x7A ? 1 : device_ == 0xA0 ? 2 : 3;
            auto& index = camera_index_[camera];
            if (read) {
                // A stable chip ID and idle status are enough for optional-camera probes.
                data_ = index == 0 ? 0x22 : index == 1 ? 0x80 : 0;
                ++index;
            } else if (index_bytes_) {
                index = static_cast<uint16_t>((index << 8) | data_);
                --index_bytes_;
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
    s.Tag("DI2C"); s.Value(bptwl_); s.Value(camera_index_);
    s.Value(data_); s.Value(control_); s.Value(device_); s.Value(index_bytes_); s.Value(index_);
    s.Value(active_); s.Value(irq_); s.Require(index_bytes_ <= 2);
    s.Value(transactions_);
}
} // namespace emugbds::inds
