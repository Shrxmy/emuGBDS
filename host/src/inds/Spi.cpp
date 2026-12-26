#include "emugbds/inds/Spi.h"

#include <algorithm>
#include "emugbds/core/StateStream.h"

namespace emugbds::inds {
namespace {

constexpr uint16_t kSpiCntWritable = 0xCF03u; // baudrate, device, size, hold, IRQ, enable
constexpr uint16_t kHold = 1u << 11;
constexpr uint16_t kIrqEnable = 1u << 14;
constexpr uint16_t kEnable = 1u << 15;
constexpr uint16_t kDeviceMask = 3u << 8;

// Writable bits of the power management registers (GBATEK "DS Power Management Device", DS Lite).
// Register 1 is the battery status; register 4 has fixed upper bits.
constexpr std::array<uint8_t, 5> kPowerWritable = {0x7Du, 0x00u, 0x01u, 0x03u, 0x07u};

// Flash instructions (ST M45PE20-compatible)
constexpr uint8_t kFlashWriteEnable = 0x06u;
constexpr uint8_t kFlashWriteDisable = 0x04u;
constexpr uint8_t kFlashReadId = 0x9Fu;
constexpr uint8_t kFlashReadStatus = 0x05u;
constexpr uint8_t kFlashRead = 0x03u;
constexpr uint8_t kFlashFastRead = 0x0Bu;
constexpr uint8_t kFlashPageWrite = 0x0Au;
constexpr uint8_t kFlashPageProgram = 0x02u;
constexpr uint8_t kFlashPageErase = 0xDBu;
constexpr uint8_t kFlashSectorErase = 0xD8u;

} // namespace

void Spi::Reset() noexcept {
    const uint8_t mac_delta = mac_delta_; // host setting, not console state
    *this = Spi{};
    mac_delta_ = mac_delta;
    power_registers_[0] = 0x0Du; // Sound amplifier and both backlights on
    power_registers_[4] = 0x40u; // DS-Lite register 4: fixed upper bits, low brightness
}


bool Spi::WriteWord(uint32_t value, uint32_t mask, std::vector<uint8_t>& firmware) {
    if ((mask & 0xFFFFu) != 0u) {
        const uint16_t old_spicnt = spicnt_;
        spicnt_ = static_cast<uint16_t>((spicnt_ & ~(mask & kSpiCntWritable)) | (value & mask & kSpiCntWritable));
        if ((spicnt_ & kEnable) == 0u || ((spicnt_ ^ old_spicnt) & kDeviceMask) != 0u) {
            Deselect(); // Disabling the bus or switching devices ends the held command.
        }
    }
    if ((mask & 0x00FF0000u) == 0u || (spicnt_ & kEnable) == 0u) {
        return false; // Only a write to SPIDATA with the bus enabled starts a transfer.
    }
    spidata_ = Transfer(static_cast<uint8_t>(value >> 16u), firmware);
    if ((spicnt_ & kHold) == 0u) {
        Deselect(); // Chip select drops after this byte: the command ends.
    }
    return (spicnt_ & kIrqEnable) != 0u;
}


void Spi::Deselect() noexcept {
    if (selected_ && device_ == Device::Firmware &&
        (flash_command_ == kFlashPageWrite || flash_command_ == kFlashPageProgram) && position_ > 4u) {
        flash_write_enabled_ = false; // A completed page write resets WEL.
    }
    selected_ = false;
}


uint8_t Spi::Transfer(uint8_t out, std::vector<uint8_t>& firmware) {
    if (!selected_) {
        selected_ = true;
        position_ = 0u;
        device_ = static_cast<Device>((spicnt_ >> 8u) & 3u);
    }
    uint8_t in = 0u;
    switch (device_) {
    case Device::PowerManagement: in = PowerTransfer(out); break;
    case Device::Firmware: in = FirmwareTransfer(out, firmware); break;
    case Device::Touchscreen: in = TouchscreenTransfer(out); break;
    default: break; // Reserved device: nothing answers.
    }
    ++position_;
    return in;
}


uint8_t Spi::FirmwareTransfer(uint8_t out, std::vector<uint8_t>& firmware) {
    if (position_ == 0u) {
        flash_command_ = out;
        flash_address_ = 0u;
        if (out == kFlashWriteEnable) {
            flash_write_enabled_ = true;
        } else if (out == kFlashWriteDisable) {
            flash_write_enabled_ = false;
        }
        return 0u;
    }
    const auto at = [&](uint32_t address) -> uint8_t* {
        return firmware.empty() ? nullptr : &firmware[address % firmware.size()];
    };
    switch (flash_command_) {
    case kFlashReadStatus:
        return flash_write_enabled_ ? 0x02u : 0x00u; // WIP is never set: writes finish instantly
    case kFlashReadId: {
        // ST M45PE20-style JEDEC ID; the capacity byte follows the image size (12h = 256 KiB).
        uint8_t capacity = 0x12u;
        for (size_t size = firmware.size(); size > 0x40000u; size >>= 1u) {
            ++capacity;
        }
        const uint8_t id[3] = {0x20u, 0x40u, capacity};
        return position_ <= 3u ? id[position_ - 1u] : 0xFFu;
    }
    case kFlashRead:
    case kFlashFastRead:
    case kFlashPageWrite:
    case kFlashPageProgram:
    case kFlashPageErase:
    case kFlashSectorErase:
        if (position_ <= 3u) {
            flash_address_ = (flash_address_ << 8u) | out; // 3-byte address, MSB first
            if (position_ == 3u && flash_write_enabled_ &&
                (flash_command_ == kFlashPageErase || flash_command_ == kFlashSectorErase)) {
                const uint32_t span = flash_command_ == kFlashPageErase ? 0x100u : 0x10000u;
                const uint32_t base = flash_address_ & ~(span - 1u);
                for (uint32_t i = 0u; i < span; ++i) {
                    if (uint8_t* byte = at(base + i)) {
                        *byte = 0xFFu;
                    }
                }
                ++firmware_revision_;
                flash_write_enabled_ = false;
            }
            return 0u;
        }
        if (flash_command_ == kFlashFastRead && position_ == 4u) {
            return 0u; // Dummy byte
        }
        if (flash_command_ == kFlashRead || flash_command_ == kFlashFastRead) {
            const uint32_t address = flash_address_++;
            const uint8_t* byte = at(address);
            if (byte != nullptr && mac_delta_ != 0u && firmware.size() >= 0x200u) {
                const uint32_t offset = address % static_cast<uint32_t>(firmware.size());
                if (offset == 0x3Bu) {
                    return static_cast<uint8_t>(*byte + mac_delta_); // the MAC's last byte
                }
                if (offset == 0x2Au || offset == 0x2Bu) {
                    // CRC16 (initial value 0) over [2Ch..2Ch+config_length), with the changed MAC.
                    const uint32_t length = std::min<uint32_t>(firmware[0x2Cu] | (firmware[0x2Du] << 8u), 0x200u - 0x2Cu);
                    uint32_t crc = 0u;
                    for (uint32_t i = 0x2Cu; i < 0x2Cu + length; ++i) {
                        crc ^= i == 0x3Bu ? static_cast<uint8_t>(firmware[i] + mac_delta_) : firmware[i];
                        for (int bit = 0; bit < 8; ++bit) {
                            crc = (crc >> 1u) ^ ((crc & 1u) != 0u ? 0xA001u : 0u);
                        }
                    }
                    return static_cast<uint8_t>(crc >> (offset == 0x2Au ? 0u : 8u));
                }
            }
            return byte != nullptr ? *byte : 0xFFu;
        }
        if (flash_write_enabled_ && (flash_command_ == kFlashPageWrite || flash_command_ == kFlashPageProgram)) {
            // Writes stay within the 256-byte page; the core saves the changed image (never the dump itself).
            const uint32_t address = (flash_address_ & ~0xFFu) | ((flash_address_ + position_ - 4u) & 0xFFu);
            if (uint8_t* byte = at(address)) {
                *byte = flash_command_ == kFlashPageWrite ? out : static_cast<uint8_t>(*byte & out);
                ++firmware_revision_;
            }
        }
        return 0u;
    default:
        return 0u; // Deep power-down / release and unknown instructions
    }
}


void Spi::PushMicrophoneSamples(const int16_t* samples, size_t count) {
    if ((power_registers_[2] & 1u) == 0u) {
        mic_samples_.clear(); // the amplifier is off: what is said now must not be heard later
        return;
    }
    mic_samples_.insert(mic_samples_.end(), samples, samples + count);
    while (mic_samples_.size() > 8192u) {
        mic_samples_.pop_front(); // the game reads slower than they arrive: keep the newest
    }
}


uint8_t Spi::TouchscreenTransfer(uint8_t out) noexcept {
    // After a control byte comes one dummy zero bit, then the result MSB first: a 12-bit result
    // is bits 11-5 in the next byte and bits 4-0 (then zeros) in the one after; an 8-bit result
    // bits 7-1, then bit 0.
    uint8_t in = 0u;
    if (sample_phase_ == 2u) {
        in = static_cast<uint8_t>(sample_ >> (sample_8bit_ ? 1u : 5u));
    } else if (sample_phase_ == 1u) {
        in = static_cast<uint8_t>(sample_ << (sample_8bit_ ? 7u : 3u));
    }
    if (sample_phase_ != 0u) {
        --sample_phase_;
    }
    if ((out & 0x80u) != 0u) { // Start bit: a control byte begins a conversion
        const uint32_t channel = (out >> 4u) & 7u;
        uint16_t value = 0u;
        if (channel == 6u) {
            // AUX: the microphone, centred on the middle of the range.
            if ((power_registers_[2] & 1u) == 0u) {
                mic_last_ = 0; // the amplifier is off, as it is until a program turns it on
            } else if (mic_blow_) {
                mic_noise_ = static_cast<uint16_t>((mic_noise_ >> 1u) ^ ((mic_noise_ & 1u) != 0u ? 0xB400u : 0u));
                const int32_t level = (mic_noise_ & 0x8000u) != 0u ? -28000 : 28000;
                mic_last_ = static_cast<int16_t>(level + static_cast<int32_t>(mic_noise_ & 0x0FFFu));
            } else if (!mic_samples_.empty()) {
                mic_last_ = mic_samples_.front();
                mic_samples_.pop_front();
            } else {
                mic_last_ = 0;
            }
            value = static_cast<uint16_t>(0x800 + mic_last_ / 16);
        } else {
            // shortcut: only X (5), Y (1) and AUX (6) are measured; pressure and temperature read 0.
            // Released, Y floats to FFFh and X to 0.
            value = channel == 1u ? (pen_down_ ? adc_y_ : uint16_t{0xFFFu}) : channel == 5u && pen_down_ ? adc_x_ : uint16_t{0u};
        }
        sample_8bit_ = (out & 0x08u) != 0u;
        sample_ = sample_8bit_ ? static_cast<uint16_t>(value >> 4u) : value;
        sample_phase_ = 2u;
    }
    return in;
}


uint8_t Spi::PowerTransfer(uint8_t out) {
    if (position_ == 0u) {
        power_index_ = out;
        return 0u;
    }
    const uint32_t index = std::min(power_index_ & 7u, 4u); // mirrored every 8; 5-7 mirror 4
    if ((power_index_ & 0x80u) != 0u) {
        return power_registers_[index]; // Register 1: battery good (0)
    }
    power_registers_[index] = static_cast<uint8_t>((power_registers_[index] & ~kPowerWritable[index]) | (out & kPowerWritable[index]));
    return 0u;
}


void Spi::SyncState(core::StateStream& s) {
    // The firmware flash contents are not included: they stay as they are in <firmware>.sav.
    s.Tag("SPI_");
    s.Value(sample_8bit_);
    s.Value(spicnt_);
    s.Value(spidata_);
    s.Value(selected_);
    s.Value(device_);
    s.Value(position_);
    s.Value(flash_command_);
    s.Value(flash_address_);
    s.Value(flash_write_enabled_);
    s.Value(power_index_);
    s.Value(power_registers_);
    s.Value(pen_down_);
    s.Value(adc_x_);
    s.Value(adc_y_);
    s.Value(sample_);
    s.Value(sample_phase_);
}

} // namespace emugbds::inds
