#pragma once

// ARM7 SPI bus (SPICNT/SPIDATA at 40001C0h) and its three devices: power
// management, the firmware flash (backed by the loaded firmware image), and the
// touchscreen controller (TSC2046-style X/Y conversions, and the microphone on AUX).
// The answer to a byte is there at once; the busy flag and the IRQ follow when the 8 bits are through.

#include <array>
#include <cstdint>
#include <deque>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

class Spi {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s, uint64_t now);
    void SyncDsiState(core::StateStream& s);
    static constexpr uint32_t kIrq = 1u << 23;

    void Reset() noexcept;
    void set_dsi_mode(bool enabled) noexcept { dsi_tsc_mode_ = enabled; }
    // Word 40001C0h: SPICNT in the low half, SPIDATA in the high half.
    uint32_t ReadWord(uint64_t now) const noexcept {
        return spicnt_ | (now < busy_until_ ? 0x80u : 0u) | (static_cast<uint32_t>(spidata_) << 16u);
    }
    void WriteWord(uint32_t value, uint32_t mask, uint64_t now, std::vector<uint8_t>& firmware);
    // When the IRQ of the byte on its way is due.
    uint64_t event_at() const noexcept { return irq_waiting_ ? busy_until_ : ~uint64_t{0}; }
    bool ConsumeIrq(uint64_t now) noexcept {
        const bool due = now >= event_at();
        irq_waiting_ = irq_waiting_ && !due;
        return due;
    }
    // Increments whenever a firmware flash write or erase changes the image.
    uint64_t firmware_revision() const noexcept { return firmware_revision_; }
    // Pen state as the touchscreen controller sees it (12-bit ADC values).
    void SetTouch(bool down, uint16_t adc_x, uint16_t adc_y) noexcept {
        pen_down_ = down;
        adc_x_ = adc_x;
        adc_y_ = adc_y;
    }
    // Microphone (TSC channel 6, AUX): `blow` stands in for blowing into it (loud noise); otherwise
    // each AUX conversion takes the next queued sample (silence once they run out).
    void SetMicrophoneBlow(bool blow) noexcept { mic_blow_ = blow; }
    // Reads of the firmware's MAC address (and the CRC over the wifi settings) see its last byte
    // plus `delta`, so emulator windows sharing one firmware dump still differ on the air. The
    // stored image is untouched.
    void set_mac_delta(uint8_t delta) noexcept { mac_delta_ = delta; }
    void PushMicrophoneSamples(const int16_t* samples, size_t count);

private:
    enum class Device : uint8_t { PowerManagement = 0, Firmware = 1, Touchscreen = 2, None = 3 };

    uint8_t Transfer(uint8_t out, uint64_t now, std::vector<uint8_t>& firmware);
    uint8_t FirmwareTransfer(uint8_t out, uint64_t now, std::vector<uint8_t>& firmware);
    uint8_t PowerTransfer(uint8_t out);
    uint8_t TouchscreenTransfer(uint8_t out) noexcept;
    uint8_t DsiTouchscreenTransfer(uint8_t out) noexcept;
    uint16_t Measure(uint32_t channel) noexcept;
    void ResetDsiTscRegisters() noexcept;
    void Deselect(uint64_t now) noexcept;

    uint64_t firmware_revision_ = 0;
    uint16_t spicnt_ = 0;
    uint8_t spidata_ = 0;
    bool selected_ = false; // Chip select held from a previous transfer
    Device device_ = Device::None; // Device selected for the current command
    uint32_t position_ = 0; // Byte index within the current command
    uint64_t busy_until_ = 0;
    bool irq_waiting_ = false;

    // Firmware flash
    uint8_t flash_command_ = 0;
    uint32_t flash_address_ = 0;
    bool flash_write_enabled_ = false;
    uint64_t flash_busy_until_ = 0; // writing or erasing
    // Power management
    uint8_t power_index_ = 0;
    std::array<uint8_t, 5> power_registers_{};
    // Touchscreen
    bool pen_down_ = false;
    uint16_t adc_x_ = 0;
    uint16_t adc_y_ = 0;
    uint16_t sample_ = 0;      // Last conversion result
    uint32_t sample_phase_ = 0; // Result bytes still to shift out (2 = high, 1 = low)
    bool sample_8bit_ = false;  // the conversion was in 8-bit mode (control bit 3)
    // DSi TSC2117-compatible paged codec/touchscreen registers (GBATEK "DSi Touchscreen/Sound Controller").
    bool dsi_tsc_mode_ = false;
    uint8_t tsc_page_ = 0;
    uint8_t tsc_reg_ = 0;
    bool tsc_read_ = false;
    uint32_t tsc_buf_pos_ = 0;
    std::array<uint8_t, 128> tsc_page0_{};
    std::array<uint8_t, 128> tsc_page1_{};
    std::array<uint8_t, 128> tsc_page3_{};
    // Microphone input. What comes from outside is not part of a state, like the buttons, but the noise's phase is.
    bool mic_blow_ = false;
    uint8_t mac_delta_ = 0;
    std::deque<int16_t> mic_samples_;
    int16_t mic_last_ = 0;
    static constexpr uint16_t kMicNoiseSeed = 0xACE1u;
    uint16_t mic_noise_ = kMicNoiseSeed; // LFSR for blowing; never 0, which it could not leave
};

} // namespace emugbds::inds
