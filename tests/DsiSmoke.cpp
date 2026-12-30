#include "emugbds/inds/Core.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {
void Top(const char* label, const std::map<uint32_t, uint64_t>& counts) {
    std::vector<std::pair<uint32_t, uint64_t>> sorted;
    for (const auto& entry : counts) if (entry.first >= 0x04000000 && entry.first < 0x05000000) sorted.push_back(entry);
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    std::cout << label;
    if (sorted.empty()) std::cout << " none";
    for (size_t i = 0; i < std::min<size_t>(12, sorted.size()); ++i)
        std::cout << " 0x" << std::hex << sorted[i].first << std::dec << ":" << sorted[i].second;
    std::cout << "\n";
}
bool CheckResetCode(const char* name, const std::filesystem::path& path, uint32_t base) {
    std::ifstream file(path, std::ios::binary);
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    uint32_t pc = 0;
    // Follow a few unconditional reset branches, without interpreting or patching the ROM.
    for (unsigned i = 0; i < 4 && pc <= bytes.size() && bytes.size() - pc >= 4; ++i) {
        uint32_t op = 0;
        for (unsigned b = 0; b < 4; ++b) op |= uint32_t(bytes[pc + b]) << (b * 8);
        if ((op & 0xFF000000) != 0xEA000000) break;
        const uint32_t next = pc + 8 + static_cast<uint32_t>(static_cast<int32_t>(op << 8) >> 6);
        if (next == pc) break;
        std::cout << name << " reset branch 0x" << std::hex << base + pc << " -> 0x" << base + next << std::dec << "\n";
        pc = next;
    }
    const bool blank = pc <= bytes.size() && bytes.size() - pc >= 32 &&
        std::all_of(bytes.begin() + pc, bytes.begin() + pc + 32, [](uint8_t byte) { return byte == 0; });
    if (blank) std::cout << name << " reset target contains 32 zero bytes; supplied ROM cannot execute Stage-1 here\n";
    return !blank;
}
void Trace(const emugbds::inds::Core& core, uint32_t frame) {
    const auto& bus = core.memory();
    std::cout << "frame=" << std::dec << frame << " ARM9=0x" << std::hex << core.arm9().r[15]
              << " ARM7=0x" << core.arm7().r[15]
              << " SCFG_A9ROM=0x" << bus.ReadDsiMemoryControl(0, 0x04004000)
              << " SCFG_A7ROM=0x" << (bus.ReadDsiMemoryControl(1, 0x04004000) >> 8)
              << " SCFG_CLK=0x" << const_cast<emugbds::inds::MemoryBus&>(bus).arm7().Read16(0x04004004)
              << " SCFG_EXT9=0x" << const_cast<emugbds::inds::MemoryBus&>(bus).arm9().Read32(0x04004008)
              << " SCFG_EXT7=0x" << const_cast<emugbds::inds::MemoryBus&>(bus).arm7().Read32(0x04004008)
              << " IF9=0x" << bus.io().iflags(0) << " IE9=0x" << bus.io().ie(0)
              << " IF7=0x" << bus.io().iflags(1) << " IE7=0x" << bus.io().ie(1)
              << " IF2=0x" << const_cast<emugbds::inds::MemoryBus&>(bus).arm7().Read32(0x0400021C)
              << " IE2=0x" << const_cast<emugbds::inds::MemoryBus&>(bus).arm7().Read32(0x04000218) << std::dec << " NAND sectors read=" << bus.io().dsi_sectors_read()
              << " AES ops=" << bus.io().dsi_aes_operations() << " I2C transfers=" << bus.io().dsi_i2c_transactions() << "\n";
}
}

int main(int argc, char** argv) {
    std::filesystem::path bios9, bios7, firmware, nand, dump, nds;
    uint32_t frames = 300;
    bool direct_launcher = false;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string option = argv[i];
            if (option == "--direct-launcher" || option == "--boot-nand-launcher") { direct_launcher = true; continue; }
            if (i + 1 >= argc) throw std::runtime_error("missing value for " + option);
            const std::string value = argv[++i];
            if (option == "--bios9") bios9 = value;
            else if (option == "--bios7") bios7 = value;
            else if (option == "--firmware") firmware = value;
            else if (option == "--nand") nand = value;
            else if (option == "--nds") nds = value;
            else if (option == "--dump-frame") dump = value;
            else if (option == "--frames") frames = static_cast<uint32_t>(std::stoul(value));
            else throw std::runtime_error("unknown option " + option);
        }
        if (bios9.empty() || bios7.empty() || firmware.empty() || nand.empty())
            throw std::runtime_error("required: --bios9 PATH --bios7 PATH --firmware PATH --nand PATH [--nds PATH | --direct-launcher] [--frames N] [--dump-frame PATH]");
        if (!dump.empty()) {
            for (const auto& input : {bios9, bios7, firmware, nand, nds}) {
                if (input.empty()) continue;
                if (std::filesystem::absolute(dump).lexically_normal() == std::filesystem::absolute(input).lexically_normal() ||
                    (std::filesystem::exists(dump) && std::filesystem::equivalent(dump, input)))
                    throw std::runtime_error("frame dump must not overwrite a system input");
            }
        }
        const bool code9 = CheckResetCode("ARM9", bios9, 0xFFFF0000);
        const bool code7 = CheckResetCode("ARM7", bios7, 0);
        auto core = std::make_unique<emugbds::inds::Core>(emugbds::inds::ConsoleModel::Dsi);
        core->set_firmware_save_in_memory(true);
        core->set_save_in_memory(true);
        std::string error;
        if (!core->Configure(bios7, bios9, firmware, emugbds::core::DsBootMode::DsFirmware, false, error) ||
            !core->LoadDsiNand(nand, error)) throw std::runtime_error(error);
        if (!nds.empty() && !core->LoadPrimaryRom(nds, error)) throw std::runtime_error(error);
        if (direct_launcher && !nds.empty()) throw std::runtime_error("--direct-launcher and --nds are mutually exclusive");
        const bool initialized = direct_launcher ? core->BootDsiMenuDirect(error) : core->Initialize(error);
        if (!initialized) std::cerr << error << "; stopped before CPU execution\n";
        if (!nds.empty()) {
            emugbds::nds::NdsCartridgeHeaderInfo header;
            if (!emugbds::nds::InspectNdsCartridgeHeader(nds, header, error)) throw std::runtime_error(error);
            std::cout << "TWL unit=" << unsigned(header.unit_code) << " ARM9i load=0x" << std::hex << header.arm9i_load_address
                << " size=0x" << header.arm9i_size << " ARM7i load=0x" << header.arm7i_load_address << " size=0x" << header.arm7i_size << std::dec << "\n";
        }
        Trace(*core, 0);
        bool ram9 = false, ram7 = false;
        for (uint32_t frame = 1; initialized && frame <= frames; ++frame) {
            if (!core->RunFrame(error)) throw std::runtime_error(error);
            const auto in_ram = [](uint32_t pc) { return pc >= 0x02000000 && pc < 0x04000000; };
            if (code9 && !ram9 && core->memory().io().dsi_sectors_read() && in_ram(core->arm9().r[15])) { ram9 = true; std::cout << "ARM9 Stage-2 candidate (NAND read + RAM/WRAM PC) "; Trace(*core, frame); }
            if (code7 && !ram7 && core->memory().io().dsi_sectors_read() && in_ram(core->arm7().r[15])) { ram7 = true; std::cout << "ARM7 Stage-2 candidate (NAND read + RAM/WRAM PC) "; Trace(*core, frame); }
            if (frame <= 10 || frame % 30 == 0 || frame == frames) Trace(*core, frame);
        }
        const auto& bus = core->memory();
        const auto lock = bus.ReadDsiMemoryControl(1, 0x04004000);
        std::cout << "boot-ROM locked: ARM9=" << bool(lock & 1) << " ARM7=" << bool(lock & 0x100)
                  << "; Stage-2 candidate: ARM9=" << ram9 << " ARM7=" << ram7 << "\n";
        const auto* pixels = core->frame_pixels();
        std::set<uint32_t> colors(pixels, pixels + 256 * 384);
        std::cout << "distinct frame colors=" << colors.size() << "\n";
        Top("ARM9 unmapped reads:", bus.arm9_unmapped().reads);
        Top("ARM9 unmapped writes:", bus.arm9_unmapped().writes);
        Top("ARM7 unmapped reads:", bus.arm7_unmapped().reads);
        Top("ARM7 unmapped writes:", bus.arm7_unmapped().writes);
        for (unsigned cpu = 0; cpu < 2; ++cpu) {
            const auto& state = cpu == 0 ? core->arm9() : core->arm7();
            auto& memory = cpu == 0 ? const_cast<emugbds::inds::MemoryBus&>(bus).arm9() : const_cast<emugbds::inds::MemoryBus&>(bus).arm7();
            std::cout << (cpu == 0 ? "ARM9" : "ARM7") << " registers:" << std::hex;
            for (unsigned r = 0; r < 16; ++r) std::cout << " r" << std::dec << r << "=" << std::hex << state.r[r];
            std::cout << " cpsr=" << state.cpsr << " code:";
            for (unsigned i = 0; i < 8; ++i) std::cout << " " << memory.Read32((state.r[15] & ~3u) + i * 4);
            std::cout << std::dec << "\n";
        }
        auto& diagnostic_bus = const_cast<emugbds::inds::MemoryBus&>(bus).arm7();
        std::cout << "TMIO registers:" << std::hex;
        for (uint32_t offset : {0u, 4u, 8u, 0xCu, 0x10u, 0x14u, 0x18u, 0x1Cu, 0x20u, 0x24u, 0x28u, 0xD8u, 0x100u})
            std::cout << " [" << offset << "]=" << diagnostic_bus.Read32(0x04004800u + offset);
        std::cout << " AES_CNT=" << diagnostic_bus.Read32(0x04004400u) << " NDMA:";
        for (unsigned ch = 0; ch < 4; ++ch) {
            std::cout << " ch" << ch << ":";
            for (unsigned word = 0; word < 7; ++word) std::cout << " " << diagnostic_bus.Read32(0x04004104u + ch * 0x1Cu + word * 4);
        }
        std::cout << std::dec << "\n";
        if (!dump.empty()) {
            std::ofstream out(dump, std::ios::binary);
            out << "P6\n256 384\n255\n";
            for (unsigned i = 0; i < 256 * 384; ++i) {
                const char rgb[]{static_cast<char>(pixels[i]), static_cast<char>(pixels[i] >> 8), static_cast<char>(pixels[i] >> 16)};
                out.write(rgb, 3);
            }
            if (!out) throw std::runtime_error("could not write frame dump");
        }
        if (!initialized) return 2;
    } catch (const std::exception& e) { std::cerr << e.what() << "\n"; return 1; }
    return 0;
}
