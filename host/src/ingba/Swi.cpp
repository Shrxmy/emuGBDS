#include "emugbds/ingba/Core.h"
#include "emugbds/arm/CpuConstants.h"
#include "emugbds/arm/DebugTrace.h"
#include "emugbds/ingba/MemoryConstants.h"
#include "emugbds/ingba/VideoConstants.h"
#include <array>
#include <cmath>
#include <cstdlib>

namespace emugbds::ingba {
namespace {

// The BIOS works with sines of 1.14 fixed-point, one for each of the 256 angles it tells apart.
int32_t Sine(uint32_t angle) noexcept {
    static const std::array<int16_t, 256u> kTable = [] {
        std::array<int16_t, 256u> table{};
        for (uint32_t i = 0u; i < table.size(); ++i) {
            table[i] = static_cast<int16_t>(std::sin(i * 3.14159265358979323846 / 128.0) * 16384.0); // rounds to zero
        }
        return table;
    }();
    return kTable[angle & 0xFFu];
}

// PA-PD for a scale (8.8) and an angle, whose low 8 bits the BIOS ignores (GBATEK).
std::array<int16_t, 4u> AffineMatrix(int32_t scale_x, int32_t scale_y, uint16_t angle) noexcept {
    const int32_t sine = Sine(angle >> 8u);
    const int32_t cosine = Sine((angle >> 8u) + 64u);
    return {static_cast<int16_t>((scale_x * cosine) >> 14), static_cast<int16_t>(-((scale_x * sine) >> 14)),
        static_cast<int16_t>((scale_y * sine) >> 14), static_cast<int16_t>((scale_y * cosine) >> 14)};
}

// SWI 09h: a series in t^2, so it drifts beyond +/-45 degrees, and games see that error (GBATEK). The
// coefficients are the ones the BIOS multiplies with. 32-bit products wrap as on the ARM7.
uint32_t ArcTan(uint32_t tangent) noexcept {
    const auto product = [](uint32_t a, uint32_t b) { return static_cast<int32_t>(a * b); };
    const uint32_t minus_square = 0u - static_cast<uint32_t>(product(tangent, tangent) >> 14);
    uint32_t sum = 0xA9u;
    for (const uint32_t coefficient : {0x390u, 0x91Cu, 0xFB6u, 0x16AAu, 0x2081u, 0x3651u, 0xA2F9u}) {
        sum = static_cast<uint32_t>(product(sum, minus_square) >> 14) + coefficient;
    }
    return static_cast<uint32_t>(product(sum, tangent) >> 16);
}

// SWI 0Ah: ArcTan of the smaller side over the larger one, from the nearest axis.
uint32_t ArcTan2(int32_t x, int32_t y) noexcept {
    if (y == 0) {
        return x < 0 ? 0x8000u : 0u;
    }
    if (x == 0) {
        return y < 0 ? 0xC000u : 0x4000u;
    }
    const auto ratio = [](int32_t a, int32_t b) { return ArcTan(static_cast<uint32_t>(static_cast<int64_t>(a) * 0x4000 / b)); };
    const int64_t width = std::abs(static_cast<int64_t>(x));
    const int64_t height = std::abs(static_cast<int64_t>(y));
    if (width > height || (width == height && (x > 0 || y > 0))) {
        return ratio(y, x) + (x < 0 ? 0x8000u : y < 0 ? 0x10000u : 0u); // yes, a tiny angle below 0 gives 10000h
    }
    return (y < 0 ? 0xC000u : 0x4000u) - ratio(x, y);
}

// SWI 1Fh: the playback rate for a MIDI key, with a straight line between two semitones.
uint32_t MidiKeyToFrequency(uint32_t frequency, uint32_t key, uint32_t fraction) noexcept {
    if (key > 178u) {
        key = 178u;
        fraction = 0xFFu;
    }
    const auto factor = [](uint32_t k) { // 2^((k - 180) / 12) as 0.32 fixed-point
        return static_cast<uint32_t>(std::llround(std::exp2((k % 12u) / 12.0) * 2147483648.0)) >> (14u - k / 12u);
    };
    const auto high = [](uint32_t a, uint32_t b) { return static_cast<uint32_t>((static_cast<uint64_t>(a) * b) >> 32u); };
    const uint32_t low = factor(key);
    return high(frequency, low + high(factor(key + 1u) - low, fraction << 24u));
}

} // namespace

bool Core::OnSoftwareInterrupt(uint8_t swi_imm, uint32_t next_pc, bool from_thumb, std::string& error) {
    if (bus_.HasBios()) {
        // The BIOS SWI dispatcher extracts a Thumb SWI immediate from
        // [SVC_LR - 2]. For a Thumb SWI, SVC LR is the ordinary next
        // instruction address (the restored CPSR supplies the Thumb state),
        // not an address with bit 0 set.
        const uint32_t return_address = next_pc;
        cpu_.EnterException(arm::kCpuModeSupervisor, arm::kSwiVectorAddress, false, return_address, true);
        return true;
    }

    const uint8_t swi = from_thumb
        ? swi_imm
        : static_cast<uint8_t>((bus_.Read32(next_pc - 4u) >> 16u) & 0xFFu);

    if (swi == 0x00u) {
        SoftReset();
        return true;
    }
    if (swi == 0x26u) { // HardReset, without the intro that only a BIOS file has
        RegisterRamReset(0xFFu);
        SoftReset();
        return true;
    }

    const uint32_t saved_cpsr = cpu_.state().cpsr;
    cpu_.WriteSpsrForMode(arm::kCpuModeSupervisor, saved_cpsr);
    uint32_t svc_cpsr = (saved_cpsr & ~arm::kCpuModeMask) | arm::kCpuModeSupervisor;
    svc_cpsr |= arm::kCpsrIrqDisableBit;
    svc_cpsr &= ~arm::kCpsrThumbBit;
    cpu_.WriteCpsr(svc_cpsr);
    cpu_.state().r[14] = next_pc | (from_thumb ? 1u : 0u);

    const bool handled = HandleSoftwareInterrupt(swi, error);
    bus_.SetBiosLatch(0xE3A02004u);

    cpu_.WriteCpsr(saved_cpsr);
    cpu_.SetThumbState(from_thumb);
    const uint32_t old_pc = cpu_.state().r[15];
    cpu_.state().r[15] = next_pc & (from_thumb ? ~1u : ~3u);
    intr_wait_pc_ = cpu_.state().r[15];
    arm::RecordPcFlowEvent("SWI.RETURN", old_pc, cpu_.state().r[15], static_cast<uint32_t>(swi_imm), cpu_.state().cpsr, cpu_.state().r[14], cpu_.state().r[13], frame_counter_);
    return handled;
}


bool Core::HandleSoftwareInterrupt(uint8_t swi_imm, std::string& error) {
    switch (swi_imm) {
    case 0x01:
        RegisterRamReset(cpu_.state().r[0]);
        return true;
    case 0x02: // Halt
        bus_.Write8(kHaltCntAddress, 0x00u);
        return true;
    case 0x03: // Stop
        bus_.Write8(kHaltCntAddress, 0x80u);
        return true;
    case 0x27: // CustomHalt
        bus_.Write8(kHaltCntAddress, static_cast<uint8_t>(cpu_.state().r[2]));
        return true;
    case 0x09:
        cpu_.state().r[0] = ArcTan(cpu_.state().r[0]);
        return true;
    case 0x0A:
        cpu_.state().r[0] = ArcTan2(static_cast<int16_t>(cpu_.state().r[0]), static_cast<int16_t>(cpu_.state().r[1]));
        return true;
    case 0x0F:
        ExecuteObjAffineSet();
        return true;
    case 0x10:
        ExecuteBitUnPack();
        return true;
    case 0x13:
        return ExecuteHuffUnComp(error);
    case 0x16: // Diff8bitUnFilterWrite8bit
    case 0x17: // Diff8bitUnFilterWrite16bit
    case 0x18: // Diff16bitUnFilter
        ExecuteDiffUnFilter(swi_imm);
        return true;
    case 0x19: // SoundBias; the BIOS gets there in small steps, to avoid a click
        bus_.Write16(kSoundBiasAddress, static_cast<uint16_t>((bus_.Io16(kSoundBiasAddress) & 0xFC00u) | (cpu_.state().r[0] != 0u ? 0x200u : 0u)));
        return true;
    case 0x1F: // MidiKey2Freq
        cpu_.state().r[0] = MidiKeyToFrequency(bus_.Read32(cpu_.state().r[0] + 4u), cpu_.state().r[1] & 0xFFu, cpu_.state().r[2] & 0xFFu);
        return true;
    case 0x25: // MultiBoot: no other console is connected
        cpu_.state().r[0] = 1u;
        return true;
    case 0x2A: // SoundDriverJmpTableCopy
        return true;
    case 0x0D: // GetBiosChecksum
        cpu_.state().r[0] = 0xBAAE187Fu;
        return true;
    case 0x0E: // BgAffineSet
        return ExecuteBgAffineSet();
    case 0x04: // IntrWait
        ExecuteIntrWait(false);
        return true;
    case 0x05: // VBlankIntrWait
        ExecuteIntrWait(true);
        return true;
    case 0x06: { // Div
        const int64_t numerator = static_cast<int64_t>(static_cast<int32_t>(cpu_.state().r[0]));
        const int64_t denominator = static_cast<int64_t>(static_cast<int32_t>(cpu_.state().r[1]));
        if (denominator == 0) {
            cpu_.state().r[0] = 0u;
            cpu_.state().r[1] = static_cast<uint32_t>(numerator);
            cpu_.state().r[3] = 0u;
            return true;
        }
        const int64_t quotient = numerator / denominator;
        const int64_t remainder = numerator % denominator;
        cpu_.state().r[0] = static_cast<uint32_t>(quotient);
        cpu_.state().r[1] = static_cast<uint32_t>(remainder);
        const int64_t abs_quotient = quotient < 0 ? -quotient : quotient;
        cpu_.state().r[3] = static_cast<uint32_t>(abs_quotient);
        return true;
    }
    case 0x07: { // DivArm (r0=denominator, r1=numerator)
        const int64_t denominator = static_cast<int64_t>(static_cast<int32_t>(cpu_.state().r[0]));
        const int64_t numerator = static_cast<int64_t>(static_cast<int32_t>(cpu_.state().r[1]));
        if (denominator == 0) {
            cpu_.state().r[0] = 0u;
            cpu_.state().r[1] = static_cast<uint32_t>(numerator);
            cpu_.state().r[3] = 0u;
            return true;
        }
        const int64_t quotient = numerator / denominator;
        const int64_t remainder = numerator % denominator;
        cpu_.state().r[0] = static_cast<uint32_t>(quotient);
        cpu_.state().r[1] = static_cast<uint32_t>(remainder);
        const int64_t abs_quotient = quotient < 0 ? -quotient : quotient;
        cpu_.state().r[3] = static_cast<uint32_t>(abs_quotient);
        return true;
    }
    case 0x08: { // Sqrt
        const double root = std::sqrt(static_cast<double>(cpu_.state().r[0]));
        cpu_.state().r[0] = static_cast<uint32_t>(root);
        return true;
    }
    case 0x0B: // CpuSet
        return ExecuteCpuSet(false);
    case 0x0C: // CpuFastSet
        return ExecuteCpuSet(true);
    case 0x11: // LZ77UnCompWram
        return ExecuteLz77UnComp(false, error);
    case 0x12: // LZ77UnCompVram
        return ExecuteLz77UnComp(true, error);
    case 0x14: // RLUnCompWram
        return ExecuteRlUnComp(false, error);
    case 0x15: // RLUnCompVram
        return ExecuteRlUnComp(true, error);
    default:
        last_unsupported_swi_ = swi_imm;
        error = "Unsupported GBA BIOS SWI: " + std::to_string(static_cast<unsigned>(swi_imm));
        return false;
    }
}


// GBATEK SWI 00h: clears the stacks and the BIOS's own variables and starts the ROM, or the program in EWRAM.
void Core::SoftReset() noexcept {
    const uint32_t entry = bus_.Read8(0x03007FFAu) != 0u ? kEwramBase : kRomBase;
    for (uint32_t address = 0x03007E00u; address < 0x03008000u; address += 4u) {
        bus_.Write32(address, 0u);
    }
    cpu_.WriteCpsr(arm::kCpuModeSystem); // first: it stores the old mode's stack pointer
    cpu_.WriteSpsrForMode(arm::kCpuModeIrq, 0u);
    cpu_.WriteSpsrForMode(arm::kCpuModeSupervisor, 0u);
    arm::CpuState& state = cpu_.state();
    std::fill(state.r.begin(), state.r.begin() + 13, 0u);
    state.banked_r13_r14_irq = {0x03007FA0u, 0u};
    state.banked_r13_r14_svc = {0x03007FE0u, 0u};
    state.r[13] = 0x03007F00u;
    state.r[14] = entry;
    state.r[15] = entry;
    cpu_.SetThumbState(false);
    intr_wait_mask_ = 0u;
    bus_.SetBiosLatch(0xE3A02004u);
}


// GBATEK SWI 01h.
void Core::RegisterRamReset(uint32_t reset_flags) {
    const uint32_t flags = reset_flags & 0xFFu;
    if ((flags & 0x01u) != 0u) {
        for (uint32_t offset = 0u; offset < 0x40000u; offset += 4u) {
            bus_.Write32(kEwramBase + offset, 0u);
        }
    }
    if ((flags & 0x02u) != 0u) {
        for (uint32_t offset = 0u; offset < 0x7E00u; offset += 4u) {
            bus_.Write32(kIwramBase + offset, 0u);
        }
    }
    if ((flags & 0x04u) != 0u) {
        for (uint32_t offset = 0u; offset < 0x400u; offset += 4u) {
            bus_.Write32(kPaletteBase + offset, 0u);
        }
    }
    if ((flags & 0x08u) != 0u) {
        for (uint32_t offset = 0u; offset < 0x18000u; offset += 4u) {
            bus_.Write32(kVramBase + offset, 0u);
        }
    }
    if ((flags & 0x10u) != 0u) {
        for (uint32_t offset = 0u; offset < 0x400u; offset += 4u) {
            bus_.Write32(kOamBase + offset, 0u);
        }
    }
    const auto clear_io = [this](uint32_t first, uint32_t end) {
        for (uint32_t offset = first; offset < end; offset += 2u) {
            bus_.Write16(kIoBase + offset, 0u);
        }
    };
    if ((flags & 0x20u) != 0u) {
        clear_io(0x120u, 0x130u); // SIO
        clear_io(0x140u, 0x15Cu);
        bus_.Write16(kRcntAddress, 0x8000u); // general-purpose mode
    }
    if ((flags & 0x40u) != 0u) {
        clear_io(0x60u, 0xA8u); // sound
        bus_.Write16(kSoundCntHAddress, 0x000Eu); // full volumes, nothing routed yet
        bus_.Write16(kSoundBiasAddress, 0x0200u);
    }
    if ((flags & 0x80u) != 0u) {
        clear_io(0x00u, 0x60u); // LCD, DMA, timers, keypad, interrupts
        clear_io(0xB0u, 0x110u);
        clear_io(0x132u, 0x134u);
        clear_io(0x200u, 0x20Au);
        for (const uint32_t offset : {0x20u, 0x26u, 0x30u, 0x36u}) {
            bus_.Write16(kIoBase + offset, 0x0100u);
        }
    }
    bus_.Write16(kDispCntAddress, 0x0080u); // forced blank, whatever the flags
}


bool Core::ExecuteCpuSet(bool fast) {
    const uint32_t source = cpu_.state().r[0];
    const uint32_t destination = cpu_.state().r[1];
    const uint32_t control = cpu_.state().r[2];
    const bool fill = (control & (1u << 24)) != 0u;
    const uint32_t source_bytes = (control & 0x001FFFFFu) * 4u;
    if ((source & 0x0E000000u) == 0u || ((source + source_bytes) & 0x0E000000u) == 0u) {
        return true; // the BIOS does not copy itself
    }

    if (fast) {
        const uint32_t words = ((control & 0x001FFFFFu) + 7u) & ~7u; // whole 32-byte blocks
        if (words == 0u) {
            return true;
        }

        const uint32_t src_base = source & ~3u;
        const uint32_t dst_base = destination & ~3u;
        if (fill) {
            const uint32_t value = bus_.Read32(src_base);
            for (uint32_t i = 0; i < words; ++i) {
                bus_.Write32(dst_base + (i * 4u), value);
            }
            return true;
        }

        for (uint32_t i = 0; i < words; ++i) {
            const uint32_t value = bus_.Read32(src_base + (i * 4u));
            bus_.Write32(dst_base + (i * 4u), value);
        }
        return true;
    }

    const bool word_copy = (control & (1u << 26)) != 0u;
    const uint32_t count = control & 0x001FFFFFu;
    if (count == 0u) {
        return true;
    }

    if (word_copy) {
        const uint32_t src_base = source & ~3u;
        const uint32_t dst_base = destination & ~3u;
        if (fill) {
            const uint32_t value = bus_.Read32(src_base);
            for (uint32_t i = 0; i < count; ++i) {
                bus_.Write32(dst_base + (i * 4u), value);
            }
            return true;
        }

        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t value = bus_.Read32(src_base + (i * 4u));
            bus_.Write32(dst_base + (i * 4u), value);
        }
        return true;
    }

    const uint32_t src_base = source & ~1u;
    const uint32_t dst_base = destination & ~1u;
    if (fill) {
        const uint16_t value = bus_.Read16(src_base);
        for (uint32_t i = 0; i < count; ++i) {
            bus_.Write16(dst_base + (i * 2u), value);
        }
        return true;
    }

    for (uint32_t i = 0; i < count; ++i) {
        const uint16_t value = bus_.Read16(src_base + (i * 2u));
        bus_.Write16(dst_base + (i * 2u), value);
    }
    return true;
}


// GBATEK SWI 04h/05h: sets IME, then halts until the game's handler reports one of the interrupts at 3007FF8h.
void Core::ExecuteIntrWait(bool force_vblank) {
    if (force_vblank) {
        cpu_.state().r[0] = 1u;
        cpu_.state().r[1] = 1u;
    }
    const uint16_t mask = static_cast<uint16_t>(cpu_.state().r[1] & 0x3FFFu);
    if ((cpu_.state().r[0] & 1u) != 0u) { // discard old flags
        bus_.Write16(kBiosIrqFlagsAddress, static_cast<uint16_t>(bus_.Read16(kBiosIrqFlagsAddress) & ~mask));
    }
    bus_.Write16(kInterruptMasterEnableAddress, 1u);
    intr_wait_mask_ = mask;
}


// True once the wait is over, or while the interrupt that woke it is still being handled.
bool Core::IntrWaitFinished() noexcept {
    if (cpu_.state().r[15] != intr_wait_pc_ || (cpu_.state().cpsr & arm::kCpuModeMask) == arm::kCpuModeIrq) {
        return true;
    }
    const uint16_t flags = bus_.Read16(kBiosIrqFlagsAddress);
    if ((flags & intr_wait_mask_) == 0u) {
        return false;
    }
    bus_.Write16(kBiosIrqFlagsAddress, static_cast<uint16_t>(flags & ~intr_wait_mask_));
    intr_wait_mask_ = 0u;
    return true;
}


bool Core::ExecuteBgAffineSet() {
    uint32_t source = cpu_.state().r[0];
    uint32_t destination = cpu_.state().r[1];
    for (uint32_t count = cpu_.state().r[2]; count != 0u; --count, source += 20u, destination += 16u) {
        const auto signed16 = [&](uint32_t offset) { return static_cast<int16_t>(bus_.Read16(source + offset)); };
        const std::array<int16_t, 4u> matrix = AffineMatrix(signed16(12u), signed16(14u), bus_.Read16(source + 16u));
        const int32_t screen_x = signed16(8u);
        const int32_t screen_y = signed16(10u);
        for (uint32_t i = 0u; i < 4u; ++i) {
            bus_.Write16(destination + i * 2u, static_cast<uint16_t>(matrix[i]));
        }
        for (uint32_t axis = 0u; axis < 2u; ++axis) { // start = texture centre - matrix x screen centre
            const uint32_t moved = static_cast<uint32_t>(matrix[axis * 2u] * screen_x) + static_cast<uint32_t>(matrix[axis * 2u + 1u] * screen_y);
            bus_.Write32(destination + 8u + axis * 4u, bus_.Read32(source + axis * 4u) - moved);
        }
    }
    return true;
}


void Core::ExecuteObjAffineSet() {
    uint32_t source = cpu_.state().r[0];
    uint32_t destination = cpu_.state().r[1];
    const uint32_t stride = cpu_.state().r[3]; // 2, or 8 to write into OAM
    for (uint32_t count = cpu_.state().r[2]; count != 0u; --count, source += 8u) {
        const std::array<int16_t, 4u> matrix = AffineMatrix(static_cast<int16_t>(bus_.Read16(source)),
            static_cast<int16_t>(bus_.Read16(source + 2u)), bus_.Read16(source + 4u));
        for (const int16_t value : matrix) {
            bus_.Write16(destination, static_cast<uint16_t>(value));
            destination += stride;
        }
    }
}


void Core::ExecuteBitUnPack() {
    const uint32_t source = cpu_.state().r[0];
    uint32_t destination = cpu_.state().r[1];
    const uint32_t info = cpu_.state().r[2];
    const uint32_t length = bus_.Read16(info);
    const uint32_t from_bits = bus_.Read8(info + 2u);
    const uint32_t to_bits = bus_.Read8(info + 3u);
    const uint32_t base = bus_.Read32(info + 4u);
    const auto power_of_two = [](uint32_t bits, uint32_t max) { return bits != 0u && bits <= max && (bits & (bits - 1u)) == 0u; };
    if (!power_of_two(from_bits, 8u) || !power_of_two(to_bits, 32u)) {
        return;
    }
    uint32_t word = 0u;
    uint32_t filled = 0u;
    for (uint32_t i = 0u; i < length; ++i) {
        const uint32_t byte = bus_.Read8(source + i);
        for (uint32_t bit = 0u; bit < 8u; bit += from_bits) {
            uint32_t unit = (byte >> bit) & ((1u << from_bits) - 1u);
            if (unit != 0u || (base >> 31u) != 0u) {
                unit += base & 0x7FFFFFFFu;
            }
            word |= unit << filled;
            filled += to_bits;
            if (filled == 32u) { // a last word that is not full is never written
                bus_.Write32(destination, word);
                destination += 4u;
                word = 0u;
                filled = 0u;
            }
        }
    }
}


bool Core::ExecuteHuffUnComp(std::string& error) {
    const uint32_t source = cpu_.state().r[0] & ~3u;
    uint32_t destination = cpu_.state().r[1];
    const uint32_t header = bus_.Read32(source);
    const uint32_t unit_bits = header & 15u;
    if ((header & 0xF0u) != 0x20u || (unit_bits != 1u && unit_bits != 2u && unit_bits != 4u && unit_bits != 8u)) {
        error = "Invalid Huffman header in SWI";
        return false;
    }
    const uint32_t root = source + 5u;
    const uint32_t tree_end = source + 4u + (bus_.Read8(source + 4u) + 1u) * 2u;
    uint32_t stream = tree_end;
    uint32_t node = root;
    uint32_t word = 0u;
    uint32_t filled = 0u;
    for (uint32_t written = 0u; written < header >> 8u;) {
        const uint32_t bits = bus_.Read32(stream);
        stream += 4u;
        for (uint32_t mask = 0x80000000u; mask != 0u && written < header >> 8u; mask >>= 1u) {
            const uint32_t right = (bits & mask) != 0u ? 1u : 0u;
            const uint32_t entry = bus_.Read8(node);
            node = (node & ~1u) + (entry & 0x3Fu) * 2u + 2u + right;
            if (node >= tree_end) {
                error = "Invalid Huffman tree in SWI";
                return false;
            }
            if ((entry & (0x80u >> right)) == 0u) {
                continue;
            }
            word |= (bus_.Read8(node) & ((1u << unit_bits) - 1u)) << filled;
            filled += unit_bits;
            node = root;
            if (filled == 32u) {
                bus_.Write32(destination, word);
                destination += 4u;
                written += 4u;
                word = 0u;
                filled = 0u;
            }
        }
    }
    return true;
}


void Core::ExecuteDiffUnFilter(uint8_t swi_imm) {
    const uint32_t source = cpu_.state().r[0] & ~3u;
    const uint32_t destination = cpu_.state().r[1];
    const uint32_t size = bus_.Read32(source) >> 8u;
    uint32_t sum = 0u;
    if (swi_imm == 0x18u) {
        for (uint32_t i = 0u; i < size; i += 2u) {
            sum += bus_.Read16(source + 4u + i);
            bus_.Write16(destination + i, static_cast<uint16_t>(sum));
        }
        return;
    }
    uint32_t previous = 0u;
    for (uint32_t i = 0u; i < size; ++i) {
        sum = (sum + bus_.Read8(source + 4u + i)) & 0xFFu;
        if (swi_imm == 0x16u) {
            bus_.Write8(destination + i, static_cast<uint8_t>(sum));
        } else if ((i & 1u) != 0u) { // VRAM takes halfwords; an odd last byte is never written
            bus_.Write16(destination + i - 1u, static_cast<uint16_t>(previous | (sum << 8u)));
        }
        previous = sum;
    }
}


bool Core::ExecuteLz77UnComp(bool vram_mode, std::string& error) {
    const uint32_t source = cpu_.state().r[0];
    const uint32_t destination = cpu_.state().r[1];
    const uint32_t header = bus_.Read32(source);
    if ((header & 0xFFu) != 0x10u) {
        error = "Invalid LZ77 header type in SWI";
        return false;
    }
    const uint32_t output_size = header >> 8u;
    if (output_size == 0u) {
        return true;
    }

    std::vector<uint8_t> output;
    output.reserve(output_size);
    uint32_t cursor = source + 4u;

    while (output.size() < output_size) {
        const uint8_t flags = bus_.Read8(cursor++);
        for (uint32_t bit = 0u; bit < 8u && output.size() < output_size; ++bit) {
            const bool compressed = (flags & (0x80u >> bit)) != 0u;
            if (!compressed) {
                output.push_back(bus_.Read8(cursor++));
                continue;
            }

            const uint8_t token_hi = bus_.Read8(cursor++);
            const uint8_t token_lo = bus_.Read8(cursor++);
            const uint32_t length = static_cast<uint32_t>((token_hi >> 4u) + 3u);
            const uint32_t displacement = ((static_cast<uint32_t>(token_hi & 0x0Fu) << 8u) | token_lo) + 1u;
            if (displacement > output.size()) {
                error = "Invalid LZ77 displacement in SWI";
                return false;
            }

            size_t copy_pos = output.size() - displacement;
            for (uint32_t i = 0u; i < length; ++i) {
                const uint8_t value = output[copy_pos++];
                output.push_back(value);
            }
        }
    }

    if (!vram_mode) {
        for (uint32_t i = 0u; i < output.size(); ++i) {
            bus_.Write8(destination + i, output[i]);
        }
        return true;
    }

    uint32_t out_addr = destination & ~1u;
    for (size_t i = 0u; i + 1u < output.size(); i += 2u) { // an odd last byte is never written
        bus_.Write16(out_addr, static_cast<uint16_t>(output[i] | (output[i + 1u] << 8u)));
        out_addr += 2u;
    }
    return true;
}


bool Core::ExecuteRlUnComp(bool vram_mode, std::string& error) {
    const uint32_t source = cpu_.state().r[0];
    const uint32_t destination = cpu_.state().r[1];
    const uint32_t header = bus_.Read32(source);
    if ((header & 0xFFu) != 0x30u) {
        error = "Invalid RL header type in SWI";
        return false;
    }
    const uint32_t output_size = header >> 8u;
    if (output_size == 0u) {
        return true;
    }

    std::vector<uint8_t> output;
    output.reserve(output_size);
    uint32_t cursor = source + 4u;

    while (output.size() < output_size) {
        const uint8_t control = bus_.Read8(cursor++);
        const bool compressed = (control & 0x80u) != 0u;
        const uint32_t count = static_cast<uint32_t>(control & 0x7Fu) + (compressed ? 3u : 1u);
        if (compressed) {
            const uint8_t value = bus_.Read8(cursor++);
            for (uint32_t i = 0u; i < count; ++i) {
                output.push_back(value);
            }
            continue;
        }

        for (uint32_t i = 0u; i < count; ++i) {
            output.push_back(bus_.Read8(cursor++));
        }
    }

    if (!vram_mode) {
        for (uint32_t i = 0u; i < output.size(); ++i) {
            bus_.Write8(destination + i, output[i]);
        }
        return true;
    }

    uint32_t out_addr = destination & ~1u;
    for (size_t i = 0u; i + 1u < output.size(); i += 2u) { // an odd last byte is never written
        bus_.Write16(out_addr, static_cast<uint16_t>(output[i] | (output[i + 1u] << 8u)));
        out_addr += 2u;
    }
    return true;
}


} // namespace emugbds::ingba
