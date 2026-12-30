#include "emugbds/inds/DsiWarmboot.h"
#include "emugbds/inds/DefaultFirmware.h"

namespace emugbds::inds {
std::optional<DsiAutoLoad> DsiAutoLoad::Parse(const std::array<uint8_t, 0x20>& bytes) {
    if (bytes[0] != 'T' || bytes[1] != 'L' || bytes[2] != 'N' || bytes[3] != 'C' ||
        bytes[5] == 0 || bytes[5] > 0x18) return {};
    const uint16_t crc = bytes[6] | (uint16_t(bytes[7]) << 8);
    if (FirmwareCrc16(0xFFFF, bytes.data() + 8, bytes[5]) != crc) return {};
    DsiAutoLoad result;
    for (unsigned i = 0; i < 8; ++i) {
        result.old_title |= uint64_t(bytes[8 + i]) << (i * 8);
        result.new_title |= uint64_t(bytes[16 + i]) << (i * 8);
    }
    for (unsigned i = 0; i < 4; ++i) result.flags |= uint32_t(bytes[24 + i]) << (i * 8);
    if (!(result.flags & 1u)) return {};
    return result;
}
} // namespace emugbds::inds
