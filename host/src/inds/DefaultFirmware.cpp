#include "emugbds/inds/DefaultFirmware.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace emugbds::inds {
namespace {

void Write16Le(std::vector<uint8_t>& buf, size_t offset, uint16_t value) noexcept {
    buf[offset] = static_cast<uint8_t>(value);
    buf[offset + 1u] = static_cast<uint8_t>(value >> 8u);
}

void Write24Le(std::vector<uint8_t>& buf, size_t offset, uint32_t value) noexcept {
    buf[offset] = static_cast<uint8_t>(value);
    buf[offset + 1u] = static_cast<uint8_t>(value >> 8u);
    buf[offset + 2u] = static_cast<uint8_t>(value >> 16u);
}

} // namespace

uint16_t FirmwareCrc16(uint16_t initial, const uint8_t* data, size_t length) noexcept {
    uint32_t crc = initial;
    for (size_t i = 0u; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1u) ^ ((crc & 1u) != 0u ? 0xA001u : 0u);
        }
    }
    return static_cast<uint16_t>(crc);
}

std::vector<uint8_t> BuildDefaultFirmware() {
    std::vector<uint8_t> fw(kDefaultFirmwareSize, 0xFFu);

    // Firmware Header (00000h-00029h, GBATEK "DS Firmware Header").
    std::fill(fw.begin(), fw.begin() + 0x1Du, 0x00u);
    fw[0x08u] = 'M';
    fw[0x09u] = 'A';
    fw[0x0Au] = 'C';
    fw[0x0Bu] = 'P';
    Write16Le(fw, 0x14u, 0x2000u); // bits 12-15: chip size / 128 KiB = 2 (256 KiB)
    fw[0x1Au] = 0x01u;             // BCD day
    fw[0x1Bu] = 0x01u;             // BCD month
    fw[0x1Cu] = 0x06u;             // BCD year
    fw[0x1Du] = 0xFFu;             // Console type: original Nintendo DS
    Write16Le(fw, 0x20u, 0x7FC0u); // User Settings Offset / 8 -> 3FE00h
    Write16Le(fw, 0x22u, 0x7EC0u);
    Write16Le(fw, 0x24u, 0x7E40u);
    Write16Le(fw, 0x26u, 0x0000u);

    // Wifi Calibration Data (0002Ah-001FFh, GBATEK "DS Firmware Wifi Calibration Data").
    // Original DS Type2 RF9008 / Mitsumi MM3155 layout matching Wifi's chip ID 1440h.
    constexpr uint16_t kWifiConfigLength = 0x0138u; // 02Ch..163h
    std::fill(fw.begin() + 0x2Cu, fw.begin() + 0x163u, 0x00u);
    Write16Le(fw, 0x2Cu, kWifiConfigLength);
    fw[0x2Eu] = 0x00u; // unused
    fw[0x2Fu] = 0x00u; // version: v1..v4
    constexpr std::array<uint8_t, 6> kDefaultMac = {0x00u, 0x09u, 0xBFu, 0x12u, 0x34u, 0x50u};
    std::copy(kDefaultMac.begin(), kDefaultMac.end(), fw.begin() + 0x36u);
    Write16Le(fw, 0x3Cu, 0x3FFEu); // enabled channels 1..13 (bits 1..13)
    Write16Le(fw, 0x3Eu, 0xFFFFu); // flags
    fw[0x40u] = 0x02u;             // RF chip type: Type2 (RF9008)
    fw[0x41u] = 0x18u;             // 24 bits per RF entry, flag bit 7 = 0
    fw[0x42u] = 0x0Cu;             // 12 initial RF entries at 0CEh
    fw[0x43u] = 0x01u;

    // Initial values for W_CONFIG_* registers (GBATEK "DS Wifi I/O Map" [Init]).
    constexpr std::array<uint16_t, 16> kWifiRegInit = {
        0x0016u, // 044h -> W_CONFIG_146h
        0x0016u, // 046h -> W_CONFIG_148h
        0x0016u, // 048h -> W_CONFIG_14Ah
        0x162Cu, // 04Ah -> W_CONFIG_14Ch
        0x0048u, // 04Ch -> W_CONFIG_120h
        0x4840u, // 04Eh -> W_CONFIG_122h
        0x0058u, // 050h -> W_CONFIG_154h
        0x0042u, // 052h -> W_CONFIG_144h
        0x0142u, // 054h -> W_CONFIG_130h
        0x8064u, // 056h -> W_CONFIG_132h
        0x0000u, // 058h -> W_CONFIG_140h
        0x2443u, // 05Ah -> W_CONFIG_142h
        0x0003u, // 05Ch -> W_POWER_TX (038h)
        0x00C8u, // 05Eh -> W_CONFIG_124h
        0x07D0u, // 060h -> W_CONFIG_128h
        0x0204u, // 062h -> W_CONFIG_150h
    };
    for (size_t i = 0u; i < kWifiRegInit.size(); ++i) {
        Write16Le(fw, 0x44u + i * 2u, kWifiRegInit[i]);
    }

    // Initial values for BB[00h..68h] at 064h..0CCh (GBATEK "DS Wifi Baseband Chip (BB)").
    fw[0x64u + 0x00u] = 0x6Du; // BB[00h] chip ID
    fw[0x64u + 0x01u] = 0x9Eu; // BB[01h] bit 7 enables RF9008
    fw[0x64u + 0x13u] = 0x00u; // BB[13h] CCA: CS only
    fw[0x64u + 0x1Eu] = 0xBBu; // BB[1Eh] external gain
    fw[0x64u + 0x35u] = 0x1Fu; // BB[35h] ED threshold
    fw[0x64u + 0x5Du] = 0x01u; // BB[5Dh] fixed on MM3155

    // Initial 24-bit values for Type2 RF[0,4,5,6,7,8,9,A,B,1,2,3] at 0CEh..0F1h
    // (GBATEK "DS Wifi RF9008 Registers").
    constexpr std::array<uint32_t, 12> kRfInit = {
        0x00C007u, // RF[00h]
        0x129C03u, // RF[04h]
        0x141728u, // RF[05h]
        0x1AE8BAu, // RF[06h]
        0x1D456Fu, // RF[07h]
        0x23FFFAu, // RF[08h]
        0x241D30u, // RF[09h]
        0x280001u, // RF[0Ah]
        0x2C0000u, // RF[0Bh]
        0x069C03u, // RF[01h]
        0x080022u, // RF[02h]
        0x0DFF6Fu, // RF[03h]
    };
    for (size_t i = 0u; i < kRfInit.size(); ++i) {
        Write24Le(fw, 0xCEu + i * 3u, kRfInit[i]);
    }

    // Channel 1..14 RF[5] and RF[6] 24-bit PLL values at 0F2h..145h.
    // RF9008 PLL: F_lo = F_ch - 374 MHz with F_ref = 22 MHz; N in RF[5] bits 17..6,
    // 24-bit fractional numerator split across RF[5] bits 5..0 and RF[6] bits 17..0.
    for (uint32_t ch = 0u; ch < 14u; ++ch) {
        const uint32_t freq_mhz = ch == 13u ? 2484u : 2412u + ch * 5u;
        const uint32_t lo_mhz = freq_mhz - 374u;
        const uint32_t n = lo_mhz / 22u;
        const uint32_t frac = static_cast<uint32_t>((static_cast<uint64_t>(lo_mhz % 22u) << 24u) / 22u);
        const uint32_t rf5 = (5u << 18u) | (n << 6u) | ((frac >> 18u) & 0x3Fu);
        const uint32_t rf6 = (6u << 18u) | (frac & 0x3FFFFu);
        Write24Le(fw, 0xF2u + ch * 6u, rf5);
        Write24Le(fw, 0xF5u + ch * 6u, rf6);
        fw[0x146u + ch] = 0xB4u; // per-channel BB[1Eh]
        fw[0x154u + ch] = 0x10u; // per-channel RF[9] bits 10..14
    }
    fw[0x162u] = 0x19u;
    fw[0x163u] = 0xFFu; // unused byte inside CRC16 range
    Write16Le(fw, 0x2Au, FirmwareCrc16(0x0000u, &fw[0x2Cu], kWifiConfigLength));

    // Wifi Internet Access Point slots 1..3 (3FA00h, 3FB00h, 3FC00h), all "not configured"
    // (GBATEK "DS Firmware Wifi Internet Access Points").
    for (size_t base : {size_t{0x3FA00u}, size_t{0x3FB00u}, size_t{0x3FC00u}}) {
        std::fill(fw.begin() + static_cast<std::ptrdiff_t>(base),
                  fw.begin() + static_cast<std::ptrdiff_t>(base + 0x100u), 0x00u);
        fw[base + 0xE7u] = 0xFFu; // Status: FFh = not configured / deleted
        fw[base + 0xEFu] = 0x00u; // Connection configured bits: all 0
        Write16Le(fw, base + 0xFEu, FirmwareCrc16(0x0000u, &fw[base], 0xFEu));
    }

    // Two User Settings copies (3FE00h and 3FF00h, GBATEK "DS Firmware User Settings").
    std::array<uint8_t, 0x70u> user{};
    const auto put16 = [&](size_t at, uint16_t v) {
        user[at] = static_cast<uint8_t>(v);
        user[at + 1u] = static_cast<uint8_t>(v >> 8u);
    };
    put16(0x00u, 5u);        // Version 5
    user[0x02u] = 0x0Bu;     // Favorite color (0..15): blue
    user[0x03u] = 1u;        // Birthday month (1..12)
    user[0x04u] = 1u;        // Birthday day (1..31)
    constexpr char kNickname[] = "emuGBDS";
    constexpr size_t kNicknameLen = sizeof(kNickname) - 1u;
    for (size_t i = 0u; i < kNicknameLen; ++i) {
        put16(0x06u + i * 2u, static_cast<uint8_t>(kNickname[i]));
    }
    put16(0x1Au, static_cast<uint16_t>(kNicknameLen));
    // Touchscreen calibration: (32,24)-(224,168) <-> ADC (896,896)-(3200,3200).
    // Exact integer slopes (12 ADC/px in X, 16 ADC/px in Y) keep every pixel 0..255 x 0..191
    // in the valid 200h..DF4h ADC range and invert 1:1 with Core::SetTouch.
    put16(0x58u, 896u);      // adc.x1
    put16(0x5Au, 896u);      // adc.y1
    user[0x5Cu] = 32u;       // scr.x1
    user[0x5Du] = 24u;       // scr.y1
    put16(0x5Eu, 3200u);     // adc.x2
    put16(0x60u, 3200u);     // adc.y2
    user[0x62u] = 224u;      // scr.x2
    user[0x63u] = 168u;      // scr.y2
    put16(0x64u, 0xEC01u);   // Language: English (1); Settings Okay bits (10,11,13,14,15) set
    user[0x66u] = 26u;       // Year (2026)
    user[0x6Cu] = 0xFFu;     // Unused (6Ch..6Fh)
    user[0x6Du] = 0xFFu;
    user[0x6Eu] = 0xFFu;
    user[0x6Fu] = 0xFFu;
    const uint16_t user_crc = FirmwareCrc16(0xFFFFu, user.data(), user.size());

    const std::array<std::pair<size_t, uint16_t>, 2> copies = {{
        {0x3FE00u, 0u},
        {0x3FF00u, 1u}, // count1 == ((count0 + 1) & 7Fh) -> copy 1 is newest
    }};
    for (const auto& [base, counter] : copies) {
        std::copy(user.begin(), user.end(), fw.begin() + static_cast<std::ptrdiff_t>(base));
        Write16Le(fw, base + 0x70u, counter);
        Write16Le(fw, base + 0x72u, user_crc);
    }

    return fw;
}

} // namespace emugbds::inds
