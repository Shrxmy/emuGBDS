#include "emugbds/inds/SlideController.h"
#include "emugbds/core/StateStream.h"

#include <algorithm>

namespace emugbds::inds {
namespace {

constexpr uint16_t kData = 1u;
constexpr uint16_t kClock = 2u;
constexpr uint16_t kPower = 4u;
constexpr uint16_t kWrite = 8u;

} // namespace

void SlideController::Move(int x, int y) noexcept {
    if (!(pins_ & kPower)) return;
    const auto accumulate = [this](int16_t& delta, int motion, uint8_t flag) {
        const int64_t total = int64_t{delta} + motion;
        if (total < -128 || total > 127) overflow_ |= flag;
        delta = static_cast<int16_t>(std::clamp<int64_t>(total, -128, 127));
    };
    accumulate(x_, x, 0x08u);
    accumulate(y_, y, 0x10u);
}

uint16_t SlideController::Read(uint32_t address) const noexcept {
    // ID 1Eh (FEFFh pulled high); A19 (address bit 20) selects the sensor data bit on bit 0.
    if (!(address & (1u << 20u))) return 0xFEFFu;
    const bool bit = (pins_ & (kPower | kWrite)) != kPower || (data_ & 0x80u);
    return static_cast<uint16_t>(0xFEFEu | static_cast<uint16_t>(bit));
}

void SlideController::Write(uint16_t pins) noexcept {
    const uint16_t old = pins_;
    pins_ = pins & 0x010Fu;
    if (!(pins_ & kPower)) {
        if (old & kPower) ResetSensor();
        return;
    }
    if ((pins_ ^ old) & kWrite) {
        if (!(pins_ & kWrite)) {
            data_ = bits_ == 8u && !(command_ & 0x80u) ? ReadSensor(command_) : 0u;
            bits_ = (pins_ & kClock) ? 0u : 1u;
            return;
        }
        command_ = 0;
        bits_ = 0;
    }
    if ((pins_ & kWrite) && (pins_ & kClock) && !(old & kClock)) {
        const uint8_t bit = static_cast<uint8_t>(pins_ & kData);
        if (bits_ < 8u) {
            command_ = static_cast<uint8_t>((command_ << 1u) | bit);
            ++bits_;
        } else if (command_ & 0x80u) {
            data_ = static_cast<uint8_t>((data_ << 1u) | bit);
            if (++bits_ == 16u) {
                const uint8_t index = command_ & 0x7Fu;
                const uint8_t value = data_;
                bits_ = 0;
                WriteSensor(index, value);
            }
        }
    } else if (!(pins_ & kWrite) && !(pins_ & kClock) && (old & kClock)) {
        if (bits_ == 0u) {
            bits_ = 1u; // first falling edge presents D7 without shifting it out
        } else {
            data_ = static_cast<uint8_t>(data_ << 1u);
            if (bits_ < 8u) ++bits_;
        }
    }
}

uint8_t SlideController::ReadSensor(uint8_t index) noexcept {
    switch (index) {
    case 0x00: return 0x03u;
    case 0x01: return 0x20u;
    case 0x02: return static_cast<uint8_t>(((x_ || y_ || overflow_) ? 0x80u : 0u) | overflow_ | ((config_ >> 4u) & 1u));
    case 0x03: {
        const auto delta = static_cast<uint8_t>(x_);
        x_ = 0;
        overflow_ &= ~0x08u;
        return delta;
    }
    case 0x04: {
        const auto delta = static_cast<uint8_t>(y_);
        y_ = 0;
        overflow_ &= ~0x10u;
        return delta;
    }
    case 0x05: return 0x40u; // stable tracking surface
    case 0x0A: return config_;
    case 0x10: return static_cast<uint8_t>(period_);
    case 0x11: return static_cast<uint8_t>(period_ >> 8u);
    default: return 0u;
    }
}

void SlideController::WriteSensor(uint8_t index, uint8_t data) noexcept {
    switch (index) {
    case 0x0A:
        if (data & 0x80u) ResetSensor();
        else config_ = data & 0x51u;
        break;
    case 0x10: period_ = static_cast<uint16_t>((period_ & 0xFF00u) | data); break;
    case 0x11: period_ = static_cast<uint16_t>((period_ & 0x00FFu) | (uint16_t{data} << 8u)); break;
    default: break;
    }
}

void SlideController::ResetSensor() noexcept {
    x_ = y_ = 0;
    overflow_ = config_ = 0;
    period_ = 0;
    command_ = data_ = bits_ = 0;
}

void SlideController::SyncState(core::StateStream& s) {
    s.Value(pins_);
    s.Value(x_);
    s.Value(y_);
    s.Value(overflow_);
    s.Value(config_);
    s.Value(period_);
    s.Value(command_);
    s.Value(data_);
    s.Value(bits_);
    s.Require(!(pins_ & ~0x010Fu) && x_ >= -128 && x_ <= 127 && y_ >= -128 && y_ <= 127 &&
        !(overflow_ & ~0x18u) && !(config_ & ~0x51u) && bits_ < 16u);
}

} // namespace emugbds::inds
