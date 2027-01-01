#include "emugbds/inds/DsiI2c.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>
namespace emugbds::inds {
namespace {
void SetByte(uint16_t& word, unsigned index, uint8_t value) { // big-endian, like all sensor registers
    word = static_cast<uint16_t>((index & 1u) ? (word & 0xFF00u) | value : (word & 0x00FFu) | (value << 8));
}
}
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
    sensors_ = {};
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
        // A0h/E0h would be cameras of another make. Consoles with the Aptina pair have nothing there, and software
        // that gets an ACK from them sets them up and uses them instead.
        active_ = device_ == 0x4A || device_ == 0x78 || device_ == 0x7A;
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
            const unsigned camera = device_ == 0x78 ? 0 : 1;
            Sensor& sensor = sensors_[camera];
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
                else if (reg16 == 0x001Au) word = sensor.misc;
                else if (reg16 == 0x301Au) word = (standby & 0x4000u) ? 0x0000u : 0x0004u;
                else if (reg16 == 0x0990u && (sensor.mcu_address & 0x7FFFu) == 0x2104u) {
                    // SEQ_STATE: 3 = preview, 7 = capture. An 8-bit access puts the byte into the low half.
                    word = static_cast<uint16_t>((sensor.capture ? 7u : 3u) << ((sensor.mcu_address & 0x8000u) ? 0u : 8u));
                }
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
                } else if (index == 0x001Au || index == 0x001Bu) {
                    SetByte(sensor.misc, index, data_);
                } else if (index == 0x098Cu || index == 0x098Du) {
                    SetByte(sensor.mcu_address, index, data_);
                } else if (index >= 0x0990u && index < 0x09A0u) {
                    SetByte(sensor.mcu_data, index, data_);
                    const unsigned variable = (sensor.mcu_address & 0x7FFFu) + (index - 0x0991u);
                    const bool complete = (index & 1u) != 0u;
                    const unsigned command = (sensor.mcu_address & 0x8000u) ? data_ : sensor.mcu_data >> 8; // see SEQ_STATE
                    if (complete && variable >= 0x2703u && variable <= 0x2709u && (variable & 1u) != 0u) {
                        sensor.size[(variable - 0x2703u) / 2u] = sensor.mcu_data;
                    } else if (complete && variable == 0x2103u && (command == 1u || command == 2u)) { // SEQ_CMD: preview, capture
                        sensor.capture = command == 2u;
                    }
                }
                ++index;
            }
        }
    } else if (read && !active_) data_ = 0xFF; // nobody drives the bus
    if (!read || start) control_ = (control_ & ~0x10) | (active_ ? 0x10 : 0);
    if (control_ & 1) active_ = false;
    irq_ |= (control_ & 0x40) != 0;
    control_ &= ~0x80;
}
DsiI2c::CameraOutput DsiI2c::camera_output() const noexcept {
    for (unsigned i = 0; i < sensors_.size(); ++i) {
        const Sensor& sensor = sensors_[i];
        if (!(sensor.misc & 0x0200u) || (camera_standby_[i] & 1u)) continue;
        const unsigned context = sensor.capture ? 2u : 0u;
        return {std::min<uint32_t>(sensor.size[context], 640u) & ~1u, std::min<uint32_t>(sensor.size[context + 1u], 480u)};
    }
    return {};
}
bool DsiI2c::TakeIrq() noexcept { const bool irq = irq_; irq_ = false; return irq; }
void DsiI2c::SyncState(core::StateStream& s) {
    s.Tag("DI2C"); s.Value(bptwl_); s.Value(camera_index_); s.Value(camera_standby_); s.Value(camera_pll_);
    s.Value(data_); s.Value(control_); s.Value(device_); s.Value(index_bytes_); s.Value(index_);
    s.Value(active_); s.Value(irq_); s.Require(index_bytes_ <= 2);
    if (s.version() >= core::StateStream::kDsiWifiVersion) s.Value(reset_requested_);
    else if (s.loading()) reset_requested_ = false;
    s.Value(transactions_);
    if (s.version() >= core::StateStream::kDsiCameraVersion) {
        for (Sensor& c : sensors_) { s.Value(c.misc); s.Value(c.mcu_address); s.Value(c.mcu_data); s.Value(c.size); s.Value(c.capture); }
    } else if (s.loading()) {
        sensors_ = {}; // off; the game switches them on again with its next camera setup
    }
}
} // namespace emugbds::inds
