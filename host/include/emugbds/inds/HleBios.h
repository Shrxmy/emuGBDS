#pragma once

// Built-in DS BIOS emulation (GBATEK "BIOS Functions" and "DS Interrupts"):
// provides small hand-assembled ARM9/ARM7 BIOS ROM images (vectors, IRQ
// dispatcher, halt/wait loops) and C++ implementations of compute/data SWIs
// when no real BIOS files are loaded.

#include <cstdint>
#include <string>

namespace emugbds::arm {
class ArmCpu;
}

namespace emugbds::inds {

class MemoryBus;

class HleBios {
public:
    static constexpr uint32_t kArm9ImageSize = 0x1000u; // mirrors across FFFF0000h..FFFF7FFFh
    static constexpr uint32_t kArm7ImageSize = 0x4000u; // 00000000h..00003FFFh

    static constexpr uint32_t kCodeEnd = 0x310u; // past the last replacement opcode

    static const uint8_t* Arm9Image() noexcept;
    static const uint8_t* Arm7Image() noexcept;

    // Handles a BIOS SWI on the ARM9 (`arm9 == true`) or ARM7 (`arm9 == false`).
    // Returns false and sets `error` for unsupported SWI numbers.
    static bool HandleSwi(
        bool arm9,
        arm::ArmCpu& cpu,
        MemoryBus& bus,
        uint8_t swi_imm,
        uint32_t next_pc,
        bool from_thumb,
        std::string& error);
};

} // namespace emugbds::inds
