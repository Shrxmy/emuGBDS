#pragma once

// Built-in 256 KiB DS firmware image (GBATEK "DS Firmware Header", "DS Firmware
// Wifi Calibration Data", "DS Firmware Wifi Internet Access Points", and
// "DS Firmware User Settings") used when no dsfirmware.bin is configured.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace emugbds::inds {

constexpr size_t kDefaultFirmwareSize = 0x40000u; // 256 KiB

// CRC16 (polynomial A001h, reflected) as used by BIOS SWI 0Eh and DS firmware blocks.
uint16_t FirmwareCrc16(uint16_t initial, const uint8_t* data, size_t length) noexcept;

// Generates a 256 KiB DS firmware image with valid header, wifi calibration/channel
// table, three unconfigured access-point slots, and two valid user-settings copies.
std::vector<uint8_t> BuildDefaultFirmware();

} // namespace emugbds::inds
