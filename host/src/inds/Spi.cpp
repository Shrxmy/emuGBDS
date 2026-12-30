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
constexpr uint8_t kFlashIgnored = 0u; // what a command counts as while the chip is still writing

// How long they typically take (GBATEK "DS Firmware Serial Flash Memory"), in cycles of the 33.51 MHz clock.
constexpr uint64_t kMillisecond = 33514u;
constexpr uint64_t kPageWriteTime = 11u * kMillisecond;
constexpr uint64_t kPageProgramTime = kMillisecond * 12u / 10u;
constexpr uint64_t kPageEraseTime = 10u * kMillisecond;
constexpr uint64_t kSectorEraseTime = 1000u * kMillisecond;

} // namespace

void Spi::ResetDsiTscRegisters() noexcept {
    tsc_page0_.fill(0);
    tsc_page1_.fill(0);
    tsc_page3_.fill(0);
    tsc_page3_[0x09u] = 0x40u; // GBATEK: Status Bits 1 reset value (ADC idle / pen up)
    tsc_page3_[0x0Eu] = 0x0Fu; // GBATEK: Pen Down Test reset value
    tsc_page3_[0x0Fu] = 0x40u; // GBATEK: Scan Mode Timer reset value
}

void Spi::Reset() noexcept {
    const uint8_t mac_delta = mac_delta_; // host setting, not console state
    *this = Spi{};
    mac_delta_ = mac_delta;
    power_registers_[0] = 0x0Du; // Sound amplifier and both backlights on
    power_registers_[4] = 0x40u; // DS-Lite register 4: fixed upper bits, low brightness
    ResetDsiTscRegisters();
}


void Spi::WriteWord(uint32_t value, uint32_t mask, uint64_t now, std::vector<uint8_t>& firmware) {
    if ((mask & 0xFFFFu) != 0u) {
        const uint16_t old_spicnt = spicnt_;
        spicnt_ = static_cast<uint16_t>((spicnt_ & ~(mask & kSpiCntWritable)) | (value & mask & kSpiCntWritable));
        if ((spicnt_ & kEnable) == 0u || ((spicnt_ ^ old_spicnt) & kDeviceMask) != 0u) {
            Deselect(now); // Disabling the bus or switching devices ends the held command.
        }
    }
    if ((mask & 0x00FF0000u) == 0u || (spicnt_ & kEnable) == 0u) {
        return; // Only a write to SPIDATA with the bus enabled starts a transfer.
    }
    spidata_ = Transfer(static_cast<uint8_t>(value >> 16u), now, firmware);
    busy_until_ = now + (64u << (spicnt_ & 3u)); // 8 bits at 4 MHz, or a half, quarter or eighth of it
    if ((spicnt_ & kHold) == 0u) {
        Deselect(now); // Chip select drops after this byte: the command ends.
    }
    irq_waiting_ = (spicnt_ & kIrqEnable) != 0u;
}


void Spi::Deselect(uint64_t now) noexcept {
    if (selected_ && device_ == Device::Firmware && flash_write_enabled_ &&
        (flash_command_ == kFlashPageWrite || flash_command_ == kFlashPageProgram) && position_ > 4u) {
        flash_busy_until_ = now + (flash_command_ == kFlashPageWrite ? kPageWriteTime : kPageProgramTime);
        flash_write_enabled_ = false; // A completed page write resets WEL.
    }
    selected_ = false;
}


uint8_t Spi::Transfer(uint8_t out, uint64_t now, std::vector<uint8_t>& firmware) {
    if (!selected_) {
        selected_ = true;
        position_ = 0u;
        device_ = static_cast<Device>((spicnt_ >> 8u) & 3u);
    }
    uint8_t in = 0u;
    switch (device_) {
    case Device::PowerManagement: in = PowerTransfer(out); break;
    case Device::Firmware: in = FirmwareTransfer(out, now, firmware); break;
    case Device::Touchscreen: in = TouchscreenTransfer(out); break;
    default: break; // Reserved device: nothing answers.
    }
    ++position_;
    return in;
}


uint8_t Spi::FirmwareTransfer(uint8_t out, uint64_t now, std::vector<uint8_t>& firmware) {
    if (position_ == 0u) {
        if (now < flash_busy_until_ && out != kFlashReadStatus) {
            out = kFlashIgnored;
        }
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
        return static_cast<uint8_t>((flash_write_enabled_ ? 0x02u : 0x00u) | (now < flash_busy_until_ ? 0x01u : 0x00u));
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
                flash_busy_until_ = now + (flash_command_ == kFlashPageErase ? kPageEraseTime : kSectorEraseTime);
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


// One conversion of the touchscreen chip, 12 bits (GBATEK "DS Touch Screen Controller").
uint16_t Spi::Measure(uint32_t channel) noexcept {
    // A finger joins the two plates of the screen, and Z1 and Z2 are the voltages on both sides of it. Rough values in
    // ohms for a pen pressed firmly: real screens differ, and games only compare pressures with each other.
    constexpr uint32_t kPlateX = 400u;
    constexpr uint32_t kPlateY = 300u;
    constexpr uint32_t kTouch = 500u;
    // 25 degrees: 600 mV that fall by 2.1 mV per degree, and a second diode 1/2573 V per kelvin above it, against 3.33 V.
    constexpr uint16_t kTemperature0 = 738u;
    constexpr uint16_t kTemperature1 = 881u;
    const uint32_t below = kPlateX * adc_x_ / 4096u;
    const uint32_t whole = kPlateY * (4096u - adc_y_) / 4096u + kTouch + below;
    switch (channel) {
    case 0u: return kTemperature0;
    case 1u: return pen_down_ ? adc_y_ : uint16_t{0xFFFu}; // released, Y floats to FFFh and X to 0
    case 3u: return pen_down_ ? static_cast<uint16_t>(4095u * below / whole) : uint16_t{0u};
    case 4u: return pen_down_ ? static_cast<uint16_t>(4095u * (below + kTouch) / whole) : uint16_t{0xFFFu};
    case 5u: return pen_down_ ? adc_x_ : uint16_t{0u};
    case 6u: break; // AUX: the microphone, centred on the middle of the range
    case 7u: return kTemperature1;
    default: return 0u; // the battery's input is grounded
    }
    if ((power_registers_[2] & 1u) == 0u) {
        mic_last_ = 0; // the amplifier is off, as it is until a program turns it on
    } else if (mic_blow_) {
        mic_noise_ = static_cast<uint16_t>((mic_noise_ >> 1u) ^ ((mic_noise_ & 1u) != 0u ? 0xB400u : 0u));
        const int32_t level = (mic_noise_ & 0x8000u) != 0u ? -28000 : 28000;
        mic_last_ = static_cast<int16_t>(level + static_cast<int32_t>(mic_noise_ & 0x0FFFu)); // it clips at any gain
    } else if (!mic_samples_.empty()) {
        // Gains of 20, 40, 80 and 160. What a PC records is already a good level, so it passes as it is at 80, which
        // Phantom Hourglass sets for its shouting.
        const int32_t amplified = mic_samples_.front() * (1 << (power_registers_[3] & 3u)) / 4;
        mic_last_ = static_cast<int16_t>(std::clamp(amplified, -0x8000, 0x7FFF));
        mic_samples_.pop_front();
    } else {
        mic_last_ = 0;
    }
    return static_cast<uint16_t>(0x800 + mic_last_ / 16);
}


uint8_t Spi::DsiTouchscreenTransfer(uint8_t out) noexcept {
    // GBATEK "DSi Touchscreen/Sound Controller (TSC)": 7-bit register index in bits 7-1,
    // direction in bit 0 (1 = read, 0 = write); index 00h selects the 8-bit register page.
    if (position_ == 0u) {
        tsc_reg_ = static_cast<uint8_t>((out >> 1u) & 0x7Fu);
        tsc_read_ = (out & 1u) != 0u;
        tsc_buf_pos_ = 0u;
        return 0u;
    }
    if (tsc_reg_ == 0u) {
        if (!tsc_read_) {
            tsc_page_ = out;
            return 0u;
        }
        return tsc_page_;
    }
    if (!tsc_read_) {
        if (tsc_page_ == 0u) {
            tsc_page0_[tsc_reg_] = out;
            if (tsc_reg_ == 0x01u && (out & 1u) != 0u) {
                ResetDsiTscRegisters();
            }
        } else if (tsc_page_ == 1u) {
            tsc_page1_[tsc_reg_] = out;
        } else if (tsc_page_ == 3u) {
            tsc_page3_[tsc_reg_] = out;
        } else if (tsc_page_ == 0xFFu && tsc_reg_ == 0x05u && out == 0u) {
            dsi_tsc_mode_ = false; // Switch back to legacy DS compatibility protocol
        }
        tsc_reg_ = static_cast<uint8_t>((tsc_reg_ + 1u) & 0x7Fu);
        return 0u;
    }
    // Page FCh: Buffer Mode Data MSB, LSB (GBATEK TSC[FCh:01h,02h]).
    // Scan X/Y fills 5 X samples followed by 5 Y samples (10 16-bit big-endian words = 20 bytes).
    if (tsc_page_ == 0xFCu) {
        const uint32_t word_index = (tsc_buf_pos_ >> 1u) % 10u;
        const bool is_lsb = (tsc_buf_pos_ & 1u) != 0u;
        ++tsc_buf_pos_;
        uint16_t sample = 0xFFFFu;
        if (pen_down_) {
            const bool is_y = word_index >= 5u;
            sample = static_cast<uint16_t>((is_y ? adc_y_ : adc_x_) & 0x0FFFu);
        }
        return is_lsb ? static_cast<uint8_t>(sample & 0xFFu) : static_cast<uint8_t>(sample >> 8u);
    }
    uint8_t value = 0u;
    if (tsc_page_ == 0u) {
        value = tsc_page0_[tsc_reg_];
    } else if (tsc_page_ == 1u) {
        value = tsc_page1_[tsc_reg_];
    } else if (tsc_page_ == 3u) {
        if (tsc_reg_ == 0x09u) {
            // GBATEK TSC[3:09h]: bit 7 = pen touch detected, bit 6 = 0 when pressed/ready, 1 when idle.
            value = pen_down_ ? 0x80u : 0x40u;
        } else if (tsc_reg_ == 0x0Eu) {
            // GBATEK TSC[3:0Eh]: bits 1-0 = 0 when pressed, non-zero when not pressed.
            value = static_cast<uint8_t>((tsc_page3_[0x0Eu] & ~0x03u) | (pen_down_ ? 0x00u : 0x03u));
        } else {
            value = tsc_page3_[tsc_reg_];
        }
    }
    tsc_reg_ = static_cast<uint8_t>((tsc_reg_ + 1u) & 0x7Fu);
    return value;
}


uint8_t Spi::TouchscreenTransfer(uint8_t out) noexcept {
    if (dsi_tsc_mode_) {
        return DsiTouchscreenTransfer(out);
    }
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
        const uint16_t value = Measure((out >> 4u) & 7u);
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


void Spi::SyncState(core::StateStream& s, uint64_t now) {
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
    if (s.version() >= 12u) {
        s.Value(mic_noise_);
        s.Require(mic_noise_ != 0u);
    } else if (s.loading()) {
        mic_noise_ = kMicNoiseSeed;
    }
    if (s.version() >= 13u) {
        s.Time(busy_until_, now);
        s.Value(irq_waiting_);
        s.Time(flash_busy_until_, now);
    } else if (s.loading()) {
        busy_until_ = flash_busy_until_ = 0u;
        irq_waiting_ = false;
    }
    if (s.loading()) {
        mic_samples_.clear(); // what was said before the load
    }
}

void Spi::SyncDsiState(core::StateStream& s) {
    s.Tag("DTSC");
    s.Value(dsi_tsc_mode_);
    s.Value(tsc_page_);
    s.Value(tsc_reg_);
    s.Value(tsc_read_);
    s.Value(tsc_buf_pos_);
    s.Value(tsc_page0_);
    s.Value(tsc_page1_);
    s.Value(tsc_page3_);
}

} // namespace emugbds::inds
