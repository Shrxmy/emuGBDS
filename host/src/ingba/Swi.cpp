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

// The times of the arithmetic calls are exact: measured on a BIOS file for some hundred values, with the caller in ROM.
uint32_t DivisionWait(uint64_t numerator, uint64_t denominator) noexcept {
    uint32_t cycles = 86u - kCallCycles;
    while (denominator <= numerator / 2u) { // it lines the two up and then goes back bit by bit
        cycles += denominator == numerator / 2u ? 8u : 13u;
        denominator *= 2u;
    }
    return cycles;
}

// SWI 08h: the BIOS improves a guess until it no longer gets smaller (Newton), and divides bit by bit each time. That is
// why the time jumps around with the value. All 72 values measured (1 to FFFFFFFFh) come out to the cycle.
uint32_t SquareRootWait(uint32_t value) noexcept {
    if (value == 0u) {
        return 115u - kCallCycles;
    }
    uint32_t cycles = 77u - kCallCycles;
    uint32_t guess = 1u;
    while (guess < value / guess) { // powers of two, so this is a shift
        guess *= 2u;
        cycles += 6u;
    }
    for (;;) {
        uint32_t shift = 0u; // lines the guess up with the value
        while (guess << shift < value / 2u) {
            ++shift;
        }
        const uint32_t digits = shift + (guess << shift == value / 2u ? 2u : 1u);
        cycles += 6u + 5u * (shift + 1u) + 8u * digits;
        const uint32_t next = (guess + value / guess) / 2u;
        if (next >= guess) {
            return cycles;
        }
        guess = next;
    }
}

// SWI 09h: a series in t^2, so it drifts beyond +/-45 degrees, and games see that error (GBATEK). The
// coefficients are the ones the BIOS multiplies with. 32-bit products wrap as on the ARM7.
struct ArcTanResult {
    uint32_t angle;
    uint32_t minus_square; // the BIOS leaves these two in r1 and r3
    uint32_t sum;
    uint32_t cycles;
};

ArcTanResult ArcTan(uint32_t tangent) noexcept {
    const auto product = [](uint32_t a, uint32_t b) { return static_cast<int32_t>(a * b); };
    const uint32_t minus_square = 0u - static_cast<uint32_t>(product(tangent, tangent) >> 14);
    uint32_t sum = 0xA9u;
    uint32_t cycles = 100u - kCallCycles + 2u * arm::ArmCpu::MultiplyCycles(tangent);
    for (const uint32_t coefficient : {0x390u, 0x91Cu, 0xFB6u, 0x16AAu, 0x2081u, 0x3651u, 0xA2F9u}) {
        cycles += arm::ArmCpu::MultiplyCycles(sum);
        sum = static_cast<uint32_t>(product(sum, minus_square) >> 14) + coefficient;
    }
    return {static_cast<uint32_t>(product(sum, tangent) >> 16), minus_square, sum, cycles};
}

// SWI 0Ah: ArcTan of the smaller side over the larger one, from the nearest axis.
// `r1` changes only where there is a polynomial to work out.
uint32_t ArcTan2(int32_t x, int32_t y, uint32_t& r1, uint32_t& cycles) noexcept {
    if (y == 0) {
        cycles = (x < 0 ? 93u : 90u) - kCallCycles;
        return x < 0 ? 0x8000u : 0u;
    }
    if (x == 0) {
        cycles = (y < 0 ? 97u : 95u) - kCallCycles;
        return y < 0 ? 0xC000u : 0x4000u;
    }
    const auto ratio = [&r1, &cycles](int32_t a, int32_t b) {
        const auto scaled = static_cast<int32_t>(static_cast<uint32_t>(a) << 14u); // 32 bits, as in the BIOS
        const ArcTanResult result = ArcTan(static_cast<uint32_t>(static_cast<int64_t>(scaled) / b));
        r1 = result.minus_square;
        cycles = result.cycles + kCallCycles + DivisionWait(static_cast<uint64_t>(std::abs(static_cast<int64_t>(scaled))),
            static_cast<uint64_t>(std::abs(static_cast<int64_t>(b)))) - 2u;
        return result.angle;
    };
    const int64_t width = std::abs(static_cast<int64_t>(x));
    const int64_t height = std::abs(static_cast<int64_t>(y));
    uint32_t angle;
    if (width > height || (width == height && (x > 0 || y > 0))) {
        angle = ratio(y, x) + (x < 0 ? 0x8000u : y < 0 ? 0x10000u : 0u); // yes, a tiny angle below 0 gives 10000h
        cycles += x < 0 ? (y < 0 ? 5u : 3u) : (y < 0 ? 3u : 0u);
    } else {
        angle = (y < 0 ? 0xC000u : 0x4000u) - ratio(x, y);
        cycles += x < 0 ? (y < 0 ? 3u : 4u) : (y < 0 ? 7u : 2u);
    }
    return angle;
}

// What a byte more takes in EWRAM than in IWRAM.
uint32_t EwramWait(uint32_t address) noexcept {
    return (address >> 24u) == 0x02u ? 2u : 0u;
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

    if (swi == 0x02u || swi == 0x03u || swi == 0x27u) { // Halt, Stop, CustomHalt
        RunInBios(swi == 0x02u ? 0u : swi == 0x03u ? 0x80u : cpu_.state().r[2] & 0xFFu, next_pc, kHleHaltAddress);
        return true;
    }

    if (swi == 0x04u || swi == 0x05u) { // IntrWait, VBlankIntrWait
        if (swi == 0x05u) {
            cpu_.state().r[0] = 1u;
            cpu_.state().r[1] = 1u;
        }
        if ((cpu_.state().r[1] & 0x3FFFu) != 0u) { // a console never returns from waiting for nothing
            RunInBios(0u, next_pc, kHleIntrWaitAddress);
        }
        return true;
    }

    if (swi == 0x0Bu || swi == 0x0Cu) { // CpuSet, CpuFastSet
        const uint32_t source = cpu_.state().r[0];
        const uint32_t bytes = (cpu_.state().r[2] & 0x001FFFFFu) * 4u;
        if (bytes != 0u && (source & 0x0E000000u) != 0u && ((source + bytes) & 0x0E000000u) != 0u) { // the BIOS does not copy itself
            // What it takes to get to the first unit, beyond our own code.
            const bool words = (cpu_.state().r[2] & (1u << 26u)) != 0u;
            const bool fill = (cpu_.state().r[2] & (1u << 24u)) != 0u;
            const uint32_t wait = swi == 0x0Cu ? (fill ? 28u : 27u) : 38u - (words ? 3u : 0u) - (fill ? 4u : 0u);
            cpu_.state().r[3] = wait / 4u;
            RunInBios(swi == 0x0Bu ? kCpuSet : kCpuFastSet, next_pc, kHleCallAddress + (3u - wait % 4u) * 4u);
            return true;
        }
    }

    const uint32_t saved_cpsr = cpu_.state().cpsr;
    cpu_.WriteSpsrForMode(arm::kCpuModeSupervisor, saved_cpsr);
    uint32_t svc_cpsr = (saved_cpsr & ~arm::kCpuModeMask) | arm::kCpuModeSupervisor;
    svc_cpsr |= arm::kCpsrIrqDisableBit;
    svc_cpsr &= ~arm::kCpsrThumbBit;
    cpu_.WriteCpsr(svc_cpsr);
    cpu_.state().r[14] = next_pc | (from_thumb ? 1u : 0u);

    swi_cycles_ = 0u;
    const bool handled = HandleSoftwareInterrupt(swi, error);
    bus_.SetBiosLatch(0xE3A02004u);

    cpu_.WriteCpsr(saved_cpsr);
    cpu_.SetThumbState(from_thumb);
    const uint32_t old_pc = cpu_.state().r[15];
    cpu_.state().r[15] = next_pc & (from_thumb ? ~1u : ~3u);
    arm::RecordPcFlowEvent("SWI.RETURN", old_pc, cpu_.state().r[15], static_cast<uint32_t>(swi_imm), cpu_.state().cpsr, cpu_.state().r[14], cpu_.state().r[13], frame_counter_);
    // Results are ready immediately. Spend the estimated time in the built-in
    // BIOS so timers and interrupts can run. VRAM contention is omitted.
    if (handled && swi_cycles_ != 0u) {
        RunTimed(swi_cycles_, next_pc);
    }
    return handled;
}


void Core::RunTimed(uint32_t cycles, uint32_t next_pc) {
    // Its loop takes 4 cycles. The rest are no-ops.
    RunInBios(std::max(cycles / 4u, 1u), next_pc, kHleCallAddress + (3u - cycles % 4u) * 4u);
}


void Core::RunInBios(uint32_t what, uint32_t next_pc, uint32_t address) {
    cpu_.EnterException(arm::kCpuModeSupervisor, address, false, next_pc, true);
    arm::CpuState& state = cpu_.state();
    state.r[13] -= 12u;
    bus_.Write32(state.r[13], state.r[11]);
    bus_.Write32(state.r[13] + 4u, state.r[12]);
    bus_.Write32(state.r[13] + 8u, state.r[14]);
    state.r[12] = what;
}


bool Core::HandleSoftwareInterrupt(uint8_t swi_imm, std::string& error) {
    switch (swi_imm) {
    case 0x01:
        RegisterRamReset(cpu_.state().r[0]);
        return true;
    case 0x09: {
        const ArcTanResult result = ArcTan(cpu_.state().r[0]);
        swi_cycles_ = result.cycles;
        cpu_.state().r[0] = result.angle;
        cpu_.state().r[1] = result.minus_square;
        cpu_.state().r[3] = result.sum;
        return true;
    }
    case 0x0A: {
        const auto x = static_cast<int32_t>(cpu_.state().r[0]);
        const auto y = static_cast<int32_t>(cpu_.state().r[1]);
        cpu_.state().r[0] = ArcTan2(x, y, cpu_.state().r[1], swi_cycles_);
        cpu_.state().r[3] = 0x170u; // where its last division returned to
        return true;
    }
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
    case 0x1A:
        SoundDriverInit(cpu_.state().r[0]);
        return true;
    case 0x1B:
        SoundDriverMode(cpu_.state().r[0]);
        return true;
    case 0x1C:
        SoundDriverMain();
        return true;
    case 0x1D:
        SoundDriverVSync();
        return true;
    case 0x1E:
        SoundChannelClear();
        return true;
    case 0x28:
        SoundDriverVSyncOff();
        return true;
    case 0x29:
        SoundDriverVSyncOn();
        return true;
    case 0x1F: // MidiKey2Freq
        cpu_.state().r[0] = MidiKeyToFrequency(bus_.Read32(cpu_.state().r[0] + 4u), cpu_.state().r[1] & 0xFFu, cpu_.state().r[2] & 0xFFu);
        return true;
    case 0x25: // MultiBoot: no other console is connected
        cpu_.state().r[0] = 1u;
        return true;
    case 0x2A: // SoundGetJumpList: games copy it and put their own functions over it
        for (uint32_t i = 0u; i < 36u; ++i) {
            bus_.Write32(cpu_.state().r[0] + i * 4u, kHleMusicPlayerAddress | 1u);
        }
        return true;
    case 0x20: // the BIOS's music player, which is not documented, by call or through that list
    case 0x21:
    case 0x22:
    case 0x23:
    case 0x24:
        last_unsupported_swi_ = swi_imm;
        error = "This game plays its music with the GBA BIOS's own player. That needs a GBA BIOS file: Settings > BIOS files";
        return false;
    case 0x0D: // GetBiosChecksum
        cpu_.state().r[0] = 0xBAAE187Fu;
        return true;
    case 0x0E: // BgAffineSet
        return ExecuteBgAffineSet();
    case 0x06: // Div
    case 0x07: { // DivArm reverses the arguments
        const bool reversed = swi_imm == 0x07;
        const int64_t numerator = static_cast<int32_t>(cpu_.state().r[reversed ? 1 : 0]);
        const int64_t denominator = static_cast<int32_t>(cpu_.state().r[reversed ? 0 : 1]);
        swi_cycles_ = reversed ? 3u : 0u;
        if (denominator == 0) {
            swi_cycles_ += DivisionWait(0u, 1u);
            cpu_.state().r[0] = numerator < 0 ? 0xFFFFFFFFu : 1u; // for -1, 0 and 1; a console hangs with the others
            cpu_.state().r[1] = static_cast<uint32_t>(numerator);
            cpu_.state().r[3] = 1u;
            return true;
        }
        const int64_t quotient = numerator / denominator;
        const int64_t remainder = numerator % denominator;
        cpu_.state().r[0] = static_cast<uint32_t>(quotient);
        cpu_.state().r[1] = static_cast<uint32_t>(remainder);
        const int64_t abs_quotient = quotient < 0 ? -quotient : quotient;
        cpu_.state().r[3] = static_cast<uint32_t>(abs_quotient);
        swi_cycles_ += DivisionWait(static_cast<uint64_t>(std::abs(numerator)), static_cast<uint64_t>(std::abs(denominator)));
        return true;
    }
    case 0x08: { // Sqrt
        swi_cycles_ = SquareRootWait(cpu_.state().r[0]);
        const double root = std::sqrt(static_cast<double>(cpu_.state().r[0]));
        cpu_.state().r[0] = static_cast<uint32_t>(root);
        return true;
    }
    case 0x0B: // CpuSet and CpuFastSet with nothing to copy
    case 0x0C:
        return true;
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
    swi_cycles_ = 151u - kCallCycles + length * (8u / from_bits) * 26u;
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
    swi_cycles_ = 139u - kCallCycles;
    for (uint32_t written = 0u; written < header >> 8u;) {
        const uint32_t bits = bus_.Read32(stream);
        stream += 4u;
        for (uint32_t mask = 0x80000000u; mask != 0u && written < header >> 8u; mask >>= 1u) {
            swi_cycles_ += 34u;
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
            swi_cycles_ += 18u;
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
    swi_cycles_ = 103u - kCallCycles + (swi_imm == 0x18u ? size / 2u : size) * (16u + EwramWait(destination));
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

    swi_cycles_ = (vram_mode ? 113u : 103u) - kCallCycles;
    const uint32_t wait = EwramWait(destination);
    std::vector<uint8_t> output;
    output.reserve(output_size);
    uint32_t cursor = source + 4u;

    while (output.size() < output_size) {
        const uint8_t flags = bus_.Read8(cursor++);
        for (uint32_t bit = 0u; bit < 8u && output.size() < output_size; ++bit) {
            const bool compressed = (flags & (0x80u >> bit)) != 0u;
            if (!compressed) {
                swi_cycles_ += vram_mode ? 26u : 23u + wait;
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

            swi_cycles_ += vram_mode ? 38u + length * 45u / 2u : 36u + length * (9u + wait * 2u); // reads back what it wrote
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

    swi_cycles_ = (vram_mode ? 120u : 116u) - kCallCycles;
    const uint32_t wait = EwramWait(destination);
    std::vector<uint8_t> output;
    output.reserve(output_size);
    uint32_t cursor = source + 4u;

    while (output.size() < output_size) {
        const uint8_t control = bus_.Read8(cursor++);
        const bool compressed = (control & 0x80u) != 0u;
        const uint32_t count = static_cast<uint32_t>(control & 0x7Fu) + (compressed ? 3u : 1u);
        swi_cycles_ += count * (vram_mode ? (compressed ? 16u : 20u) : (compressed ? 7u : 14u) + wait);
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
