#include "emugbds/nds/NdsCartridgeHeader.h"

#include <array>
#include <cctype>
#include <fstream>

namespace emugbds::nds {
namespace {

constexpr std::size_t kHeaderReadSize = 0x200;

uint32_t ReadLe32(const uint8_t* bytes) {
    return static_cast<uint32_t>(bytes[0]) |
        (static_cast<uint32_t>(bytes[1]) << 8) |
        (static_cast<uint32_t>(bytes[2]) << 16) |
        (static_cast<uint32_t>(bytes[3]) << 24);
}

bool IsPrintableAscii(uint8_t value) {
    return value >= 0x20 && value <= 0x7E;
}

std::string DecodeAsciiField(const uint8_t* field, std::size_t size) {
    std::string decoded;
    decoded.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
        const uint8_t value = field[i];
        if (value == 0) {
            break;
        }
        decoded.push_back(IsPrintableAscii(value) ? static_cast<char>(value) : '?');
    }
    while (!decoded.empty() && decoded.back() == ' ') {
        decoded.pop_back();
    }
    return decoded;
}

} // namespace

bool InspectNdsCartridgeHeader(
    const std::filesystem::path& rom_path,
    NdsCartridgeHeaderInfo& info,
    std::string& error) {
    std::ifstream input(rom_path, std::ios::binary);
    if (!input.is_open()) {
        error = "Failed to open NDS ROM for header inspection: " + rom_path.u8string();
        return false;
    }

    std::array<uint8_t, 0x1000> header{};
    if (!input.read(reinterpret_cast<char*>(header.data()), kHeaderReadSize)) {
        info = {};
        error = "NDS ROM is too small to contain a valid header: " + rom_path.u8string();
        return false;
    }
    size_t size = kHeaderReadSize;
    if ((header[0x12] == 2 || header[0x12] == 3) &&
        input.read(reinterpret_cast<char*>(header.data() + size), header.size() - size)) size = header.size();
    return InspectNdsCartridgeHeader(header.data(), size, info, error);
}

bool InspectNdsCartridgeHeader(const uint8_t* header, size_t size,
    NdsCartridgeHeaderInfo& info, std::string& error) {
    info = {};
    error.clear();
    if (!header || size < kHeaderReadSize) {
        error = "NDS image is too small to contain a valid header";
        return false;
    }

    info.title = DecodeAsciiField(&header[0x00], 12);
    info.game_code = DecodeAsciiField(&header[0x0C], 4);
    info.maker_code = DecodeAsciiField(&header[0x10], 2);
    info.unit_code = header[0x12];
    info.device_type = header[0x13];
    info.device_capacity = header[0x14];
    info.rom_version = header[0x1E];
    info.autostart = header[0x1F];

    info.arm9_rom_offset = ReadLe32(&header[0x20]);
    info.arm9_entry_address = ReadLe32(&header[0x24]);
    info.arm9_ram_address = ReadLe32(&header[0x28]);
    info.arm9_size = ReadLe32(&header[0x2C]);

    info.arm7_rom_offset = ReadLe32(&header[0x30]);
    info.arm7_entry_address = ReadLe32(&header[0x34]);
    info.arm7_ram_address = ReadLe32(&header[0x38]);
    info.arm7_size = ReadLe32(&header[0x3C]);

    info.used_size = ReadLe32(&header[0x80]);

    // Inspection still identifies short images for the frontend's DSi warning.
    // Direct boot separately requires a complete extended header.
    if ((info.unit_code == 2 || info.unit_code == 3) &&
        size >= 0x1000) {
        info.has_dsi_header = true;
        info.dsi_flags = header[0x1C];
        info.dsi_application_flags = header[0x1BF];
        info.dsi_wramcnt = header[0x1AF];
        for (unsigned i = 0; i < 8; ++i) info.mbk[i] = ReadLe32(&header[0x180 + i * 4]);
        info.mbk[8] = ReadLe32(&header[0x1AC]) & 0xFFFFFFu;
        for (unsigned i = 0; i < 3; ++i) info.arm7_mbk[i] = ReadLe32(&header[0x1A0 + i * 4]);
        info.arm9i_rom_offset = ReadLe32(&header[0x1C0]);
        info.arm9i_load_address = ReadLe32(&header[0x1C8]);
        info.arm9i_size = ReadLe32(&header[0x1CC]);
        info.arm7i_rom_offset = ReadLe32(&header[0x1D0]);
        info.arm7i_load_address = ReadLe32(&header[0x1D8]);
        info.arm7i_size = ReadLe32(&header[0x1DC]);
        for (unsigned i = 0; i < 2; ++i) {
            info.modcrypt_offset[i] = ReadLe32(&header[0x220 + i * 8]);
            info.modcrypt_size[i] = ReadLe32(&header[0x224 + i * 8]);
        }
        info.title_id = ReadLe32(&header[0x230]) | (uint64_t{ReadLe32(&header[0x234])} << 32);
    }

    info.has_dual_arm_payload =
        info.arm9_size > 0 && info.arm7_size > 0 &&
        info.arm9_rom_offset > 0 && info.arm7_rom_offset > 0;
    return true;
}

bool ReadNdsBannerIcon(const std::filesystem::path& path, std::array<uint32_t, 32 * 32>& out_rgba) {
    out_rgba.fill(0u);
    std::ifstream input(path, std::ios::binary);
    std::array<uint8_t, 4> pointer{};
    if (!input.seekg(0x68) || !input.read(reinterpret_cast<char*>(pointer.data()), pointer.size())) {
        return false;
    }
    const uint32_t offset = ReadLe32(pointer.data());
    std::array<uint8_t, 0x240> banner{}; // version and checksums, the bitmap at 20h, the palette at 220h
    if (offset < kHeaderReadSize || !input.seekg(static_cast<std::streamoff>(offset)) ||
        !input.read(reinterpret_cast<char*>(banner.data()), banner.size())) {
        return false;
    }
    const uint32_t version = banner[0] | (static_cast<uint32_t>(banner[1]) << 8);
    if (version != 1u && version != 2u && version != 3u && version != 0x103u) { // erased or other data
        return false;
    }
    bool visible = false;
    for (std::size_t i = 0; i < out_rgba.size(); ++i) { // 4x4 tiles of 8x8 pixels, the left pixel in the low nibble
        const std::size_t x = (i / 64u % 4u) * 8u + i % 8u;
        const std::size_t y = (i / 256u) * 8u + i / 8u % 8u;
        const uint32_t index = (banner[0x20u + i / 2u] >> ((i & 1u) * 4u)) & 15u;
        if (index == 0u) {
            continue; // transparent
        }
        const uint32_t color = banner[0x220u + index * 2u] | (static_cast<uint32_t>(banner[0x221u + index * 2u]) << 8);
        const auto channel = [color](uint32_t shift) {
            const uint32_t five = (color >> shift) & 31u;
            return (five << 3) | (five >> 2);
        };
        out_rgba[y * 32u + x] = 0xFF000000u | (channel(10u) << 16) | (channel(5u) << 8) | channel(0u);
        visible = true;
    }
    return visible;
}

} // namespace emugbds::nds
