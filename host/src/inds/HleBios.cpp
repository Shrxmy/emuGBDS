#include "emugbds/inds/HleBios.h"

#include "emugbds/arm/ArmCpu.h"
#include "emugbds/arm/CpuConstants.h"
#include "emugbds/inds/MemoryBus.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace emugbds::inds {
namespace {

// Built-in BIOS routine offsets from each CPU's BIOS base (FFFF0000h for ARM9, 0 for ARM7).
constexpr uint32_t kIrqHandlerOffset = 0x040u;
constexpr uint32_t kWaitByLoopOffset = 0x080u;
constexpr uint32_t kHaltOffset = 0x0A0u;
constexpr uint32_t kSleepOffset = 0x0C0u;
constexpr uint32_t kCustomHaltOffset = 0x0E0u;
constexpr uint32_t kIntrWaitOffset = 0x100u;
constexpr uint32_t kCallbackReturnOffset = 0x200u;
constexpr uint32_t kCpuFastSetOffset = 0x220u;

constexpr uint32_t kCondEq = 0x0u;
constexpr uint32_t kCondGt = 0xCu;
constexpr uint32_t kCondAl = 0xEu;

constexpr uint32_t EncodeBranch(uint32_t cond, uint32_t from_offset, uint32_t to_offset) noexcept {
    const int32_t words = (static_cast<int32_t>(to_offset) - static_cast<int32_t>(from_offset + 8u)) / 4;
    return (cond << 28u) | 0x0A000000u | (static_cast<uint32_t>(words) & 0x00FFFFFFu);
}

template <size_t N>
void WriteWord(std::array<uint8_t, N>& image, uint32_t offset, uint32_t word) noexcept {
    image[offset + 0u] = static_cast<uint8_t>(word & 0xFFu);
    image[offset + 1u] = static_cast<uint8_t>((word >> 8u) & 0xFFu);
    image[offset + 2u] = static_cast<uint8_t>((word >> 16u) & 0xFFu);
    image[offset + 3u] = static_cast<uint8_t>((word >> 24u) & 0xFFu);
}

template <size_t N>
void WriteVectors(std::array<uint8_t, N>& image) noexcept {
    for (uint32_t vec = 0x00u; vec <= 0x1Cu; vec += 4u) {
        WriteWord(image, vec, EncodeBranch(kCondAl, vec, vec)); // B .
    }
    WriteWord(image, 0x18u, EncodeBranch(kCondAl, 0x18u, kIrqHandlerOffset)); // IRQ -> IrqHandler
    WriteWord(image, kCallbackReturnOffset, EncodeBranch(kCondAl, kCallbackReturnOffset, kCallbackReturnOffset));
}

template <size_t N>
void WriteWaitByLoop(std::array<uint8_t, N>& image) noexcept {
    uint32_t pc = kWaitByLoopOffset;
    const auto emit = [&](uint32_t w) { WriteWord(image, pc, w); pc += 4u; };
    const uint32_t loop = pc;
    emit(0xE2500001u); // SUBS r0, r0, #1
    emit(EncodeBranch(kCondGt, pc, loop)); // BGT loop
    emit(0xE1B0F00Eu); // MOVS pc, lr
}

// Original replacement routine, assembled from GBATEK's transfer semantics.
// Keep writes on the emulated CPU timeline so the other CPU, DMA and IRQs
// can interleave with a large memory transfer.
template <size_t N>
void WriteCpuFastSet(std::array<uint8_t, N>& image) noexcept {
    uint32_t pc = kCpuFastSetOffset;
    const auto emit = [&](uint32_t word) { WriteWord(image, pc, word); pc += 4u; };
    const auto branch = [&]() { const uint32_t at = pc; emit(0u); return at; };
    const auto patch = [&](uint32_t at, uint32_t cond, uint32_t target) { WriteWord(image, at, EncodeBranch(cond, at, target)); };
    emit(0xE14F3000u); // mrs r3,spsr
    emit(0xE92D4008u); // push {r3,lr}: only exception state on the small SVC stack
    emit(0xE3C3303Fu); // bic r3,r3,#3Fh (mode and Thumb)
    emit(0xE383301Fu); // orr r3,r3,#1Fh (ARM system mode, caller's IRQ mask)
    emit(0xE121F003u); // msr cpsr_c,r3
    emit(0xE92D1FF5u); // push {r0,r2,r4-r12} on the calling thread's stack
    emit(0xE3C00003u); // bic r0,r0,#3
    emit(0xE3C11003u); // bic r1,r1,#3
    emit(0xE1A0C582u); // mov r12,r2,lsl #11
    emit(0xE1A0C5ACu); // mov r12,r12,lsr #11 (21-bit word count)
    emit(0xE1A0B2ACu); // mov r11,r12,lsr #5 (only first quarter in blocks)
    emit(0xE3120401u); // tst r2,#01000000h
    const uint32_t to_fill = branch();
    emit(0xE35B0000u); // cmp r11,#0
    const uint32_t to_copy_tail = branch();
    const uint32_t copy_block = pc;
    emit(0xE8B007F8u); // ldmia r0!,{r3-r10}
    emit(0xE8A107F8u); // stmia r1!,{r3-r10}
    emit(0xE24CC008u); // sub r12,r12,#8
    emit(0xE25BB001u); // subs r11,r11,#1
    emit(EncodeBranch(1u, pc, copy_block));
    const uint32_t copy_tail = pc;
    emit(0xE35C0000u); // cmp r12,#0
    const uint32_t copy_done = branch();
    const uint32_t copy_word = pc;
    emit(0xE4903004u); // ldr r3,[r0],#4
    emit(0xE4813004u); // str r3,[r1],#4
    emit(0xE25CC001u); // subs r12,r12,#1
    emit(EncodeBranch(1u, pc, copy_word));
    const uint32_t copy_exit = branch();
    const uint32_t fill = pc;
    emit(0xE5903000u); // ldr r3,[r0]
    for (uint32_t reg = 4u; reg <= 10u; ++reg) emit(0xE1A00003u | (reg << 12u));
    emit(0xE35B0000u); // cmp r11,#0
    const uint32_t to_fill_tail = branch();
    const uint32_t fill_block = pc;
    emit(0xE8A107F8u); // stmia r1!,{r3-r10}
    emit(0xE24CC008u); // sub r12,r12,#8
    emit(0xE25BB001u); // subs r11,r11,#1
    emit(EncodeBranch(1u, pc, fill_block));
    const uint32_t fill_tail = pc;
    emit(0xE35C0000u); // cmp r12,#0
    const uint32_t fill_done = branch();
    const uint32_t fill_word = pc;
    emit(0xE4813004u); // str r3,[r1],#4
    emit(0xE25CC001u); // subs r12,r12,#1
    emit(EncodeBranch(1u, pc, fill_word));
    const uint32_t done = pc;
    emit(0xE8BD1FF5u); // pop {r0,r2,r4-r12}
    emit(0xE10F3000u); // mrs r3,cpsr
    emit(0xE3C3301Fu); // bic r3,r3,#1Fh
    emit(0xE3833093u); // orr r3,r3,#93h (SVC, IRQs masked for exception return)
    emit(0xE121F003u); // msr cpsr_c,r3
    emit(0xE8BD4008u); // pop {r3,lr}
    emit(0xE16FF003u); // msr spsr_cxsf,r3
    emit(0xE1B0F00Eu); // movs pc,lr
    patch(to_fill, 1u, fill);
    patch(to_copy_tail, 0u, copy_tail);
    patch(copy_done, 0u, done);
    patch(copy_exit, 14u, done);
    patch(to_fill_tail, 0u, fill_tail);
    patch(fill_done, 0u, done);
}

std::array<uint8_t, HleBios::kArm9ImageSize> BuildArm9Image() noexcept {
    std::array<uint8_t, HleBios::kArm9ImageSize> image{};
    WriteVectors(image);
    WriteWaitByLoop(image);
    WriteCpuFastSet(image);

    // ARM9 IRQ handler (GBATEK "DS Interrupts"): read DTCM base from CP15 c9,c1,0,
    // call handler at [DTCM+3FFCh] (ARM or Thumb via bit 0), restore, return.
    {
        uint32_t pc = kIrqHandlerOffset;
        const auto emit = [&](uint32_t w) { WriteWord(image, pc, w); pc += 4u; };
        emit(0xE92D500Fu); // STMFD sp!, {r0-r3, r12, lr}
        emit(0xEE19CF11u); // MRC   p15, 0, r12, c9, c1, 0  (DTCM region register)
        emit(0xE1A0C62Cu); // MOV   r12, r12, LSR #12
        emit(0xE1A0C60Cu); // MOV   r12, r12, LSL #12       (r12 = DTCM base)
        emit(0xE28CCA04u); // ADD   r12, r12, #0x4000       (r12 = DTCM + 4000h)
        emit(0xE3A00301u); // MOV   r0, #0x04000000         (r0 = I/O base)
        emit(0xE51CC004u); // LDR   r12, [r12, #-4]         (r12 = [DTCM + 3FFCh])
        emit(0xE35C0000u); // CMP   r12, #0
        emit(0x112FFF3Cu); // BLXNE r12                     (call ARM/Thumb handler)
        emit(0xE8BD500Fu); // LDMFD sp!, {r0-r3, r12, lr}
        emit(0xE25EF004u); // SUBS  pc, lr, #4
    }

    // ARM9 Halt (SWI 06h): CP15 wait-for-interrupt (destroys r0 per GBATEK).
    {
        uint32_t pc = kHaltOffset;
        const auto emit = [&](uint32_t w) { WriteWord(image, pc, w); pc += 4u; };
        emit(0xE3A00000u); // MOV  r0, #0
        emit(0xEE070F90u); // MCR  p15, 0, r0, c7, c0, 4    (wait for interrupt)
        emit(0xE1B0F00Eu); // MOVS pc, lr
    }

    // ARM9 IntrWait (SWI 04h / 05h): waits in CP15 halt until any bit in r1 is set
    // in [DTCM+3FF8h], letting the ARM7 and hardware keep running and servicing IRQs.
    {
        uint32_t pc = kIntrWaitOffset;
        const auto emit = [&](uint32_t w) { WriteWord(image, pc, w); pc += 4u; };
        emit(0xE14F3000u); // MRS   r3, spsr
        emit(0xE92D5018u); // STMFD sp!, {r3, r4, r12, lr}
        emit(0xEE19CF11u); // MRC   p15, 0, r12, c9, c1, 0  (DTCM region register)
        emit(0xE1A0C62Cu); // MOV   r12, r12, LSR #12
        emit(0xE1A0C60Cu); // MOV   r12, r12, LSL #12
        emit(0xE28CCA04u); // ADD   r12, r12, #0x4000
        emit(0xE24CC008u); // SUB   r12, r12, #8            (r12 = DTCM + 3FF8h)
        emit(0xE3A04301u); // MOV   r4, #0x04000000         (r4 = I/O base)
        emit(0xE3A03001u); // MOV   r3, #1
        emit(0xE5843208u); // STR   r3, [r4, #0x208]        (IME = 1)
        // The NDS9 BIOS waits for one IRQ even when r0 = 0 and the flag is already set (GBATEK
        // "IntrWait", "NDS9: BUG"); r0 only decides whether that old flag then still counts.
        emit(0xE3500000u); // CMP   r0, #0
        emit(0x159C3000u); // LDRNE r3, [r12]
        emit(0x11C33001u); // BICNE r3, r3, r1
        emit(0x158C3000u); // STRNE r3, [r12]

        const uint32_t wait_loop = pc;
        emit(0xE3A03001u); // MOV   r3, #1
        emit(0xE5843208u); // STR   r3, [r4, #0x208]        (IME = 1)
        emit(0xE3A00000u); // MOV   r0, #0
        emit(0xEE070F90u); // MCR   p15, 0, r0, c7, c0, 4   (halt until enabled IRQ)
        emit(0xE10F3000u); // MRS   r3, cpsr
        emit(0xE3C33080u); // BIC   r3, r3, #0x80           (unmask IRQs so handler runs)
        emit(0xE121F003u); // MSR   cpsr_c, r3
        emit(0xE3833080u); // ORR   r3, r3, #0x80           (re-mask IRQs)
        emit(0xE121F003u); // MSR   cpsr_c, r3
        emit(0xE59C3000u); // LDR   r3, [r12]               (re-check [DTCM + 3FF8h])
        emit(0xE1130001u); // TST   r3, r1
        emit(EncodeBranch(kCondEq, pc, wait_loop)); // BEQ wait_loop
        emit(0xE1C33001u); // BIC   r3, r3, r1
        emit(0xE58C3000u); // STR   r3, [r12]

        emit(0xE8BD5018u); // LDMFD sp!, {r3, r4, r12, lr}
        emit(0xE16FF003u); // MSR   spsr_cxsf, r3
        emit(0xE1B0F00Eu); // MOVS  pc, lr
    }

    return image;
}

std::array<uint8_t, HleBios::kArm7ImageSize> BuildArm7Image() noexcept {
    std::array<uint8_t, HleBios::kArm7ImageSize> image{};
    WriteVectors(image);
    WriteWaitByLoop(image);
    WriteCpuFastSet(image);

    // ARM7 IRQ handler (GBATEK "DS Interrupts"): call handler at [03FFFFFCh] ([0380FFFCh]),
    // restore, and return with SUBS pc, lr, #4.
    {
        uint32_t pc = kIrqHandlerOffset;
        const auto emit = [&](uint32_t w) { WriteWord(image, pc, w); pc += 4u; };
        emit(0xE92D500Fu); // STMFD sp!, {r0-r3, r12, lr}
        emit(0xE3A00301u); // MOV   r0, #0x04000000         (ptr+4 to 03FFFFFCh)
        emit(0xE28FE008u); // ADD   lr, pc, #8              (return address = LDMFD below)
        emit(0xE510C004u); // LDR   r12, [r0, #-4]          (r12 = [0380FFFCh])
        emit(0xE35C0000u); // CMP   r12, #0
        emit(0x112FFF1Cu); // BXNE  r12                     (jump to ARM handler)
        emit(0xE8BD500Fu); // LDMFD sp!, {r0-r3, r12, lr}
        emit(0xE25EF004u); // SUBS  pc, lr, #4
    }

    // ARM7 Halt (SWI 06h): write 80h to HALTCNT (4000301h), all registers preserved.
    {
        uint32_t pc = kHaltOffset;
        const auto emit = [&](uint32_t w) { WriteWord(image, pc, w); pc += 4u; };
        emit(0xE92D0003u); // STMFD sp!, {r0, r1}
        emit(0xE3A00301u); // MOV   r0, #0x04000000
        emit(0xE3A01080u); // MOV   r1, #0x80
        emit(0xE5C01301u); // STRB  r1, [r0, #0x301]        (HALTCNT = 80h)
        emit(0xE8BD0003u); // LDMFD sp!, {r0, r1}
        emit(0xE1B0F00Eu); // MOVS  pc, lr
    }

    // ARM7 Sleep (SWI 07h): write C0h to HALTCNT (4000301h).
    {
        uint32_t pc = kSleepOffset;
        const auto emit = [&](uint32_t w) { WriteWord(image, pc, w); pc += 4u; };
        emit(0xE92D0003u); // STMFD sp!, {r0, r1}
        emit(0xE3A00301u); // MOV   r0, #0x04000000
        emit(0xE3A010C0u); // MOV   r1, #0xC0
        emit(0xE5C01301u); // STRB  r1, [r0, #0x301]        (HALTCNT = C0h)
        emit(0xE8BD0003u); // LDMFD sp!, {r0, r1}
        emit(0xE1B0F00Eu); // MOVS  pc, lr
    }

    // ARM7 CustomHalt (SWI 1Fh): write r2 to HALTCNT (4000301h).
    {
        uint32_t pc = kCustomHaltOffset;
        const auto emit = [&](uint32_t w) { WriteWord(image, pc, w); pc += 4u; };
        emit(0xE92D0001u); // STMFD sp!, {r0}
        emit(0xE3A00301u); // MOV   r0, #0x04000000
        emit(0xE5C02301u); // STRB  r2, [r0, #0x301]        (HALTCNT = r2)
        emit(0xE8BD0001u); // LDMFD sp!, {r0}
        emit(0xE1B0F00Eu); // MOVS  pc, lr
    }

    // ARM7 IntrWait (SWI 04h / 05h): waits in HALTCNT halt until any bit in r1 is set
    // in [03FFFFF8h] ([0380FFF8h]).
    {
        uint32_t pc = kIntrWaitOffset;
        const auto emit = [&](uint32_t w) { WriteWord(image, pc, w); pc += 4u; };
        emit(0xE14F3000u); // MRS   r3, spsr
        emit(0xE92D5018u); // STMFD sp!, {r3, r4, r12, lr}
        emit(0xE3A04301u); // MOV   r4, #0x04000000         (r4 = I/O base)
        emit(0xE244C008u); // SUB   r12, r4, #8             (r12 = 03FFFFF8h = 0380FFF8h)
        emit(0xE3A03001u); // MOV   r3, #1
        emit(0xE5843208u); // STR   r3, [r4, #0x208]        (IME = 1)
        emit(0xE59C3000u); // LDR   r3, [r12]               (check existing IRQ flags)
        emit(0xE1130001u); // TST   r3, r1
        emit(0xE1C33001u); // BIC   r3, r3, r1
        emit(0xE58C3000u); // STR   r3, [r12]
        const uint32_t br_to_wait = pc;
        emit(0u);          // BEQ   wait_loop (patched below)
        emit(0xE3500000u); // CMP   r0, #0                  (discard_old == 0?)
        const uint32_t br_to_done = pc;
        emit(0u);          // BEQ   done (patched below)

        const uint32_t wait_loop = pc;
        emit(0xE3A03001u); // MOV   r3, #1
        emit(0xE5843208u); // STR   r3, [r4, #0x208]        (IME = 1)
        emit(0xE3A00080u); // MOV   r0, #0x80
        emit(0xE5C40301u); // STRB  r0, [r4, #0x301]        (HALTCNT = 80h)
        emit(0xE10F3000u); // MRS   r3, cpsr
        emit(0xE3C33080u); // BIC   r3, r3, #0x80           (unmask IRQs so handler runs)
        emit(0xE121F003u); // MSR   cpsr_c, r3
        emit(0xE3833080u); // ORR   r3, r3, #0x80           (re-mask IRQs)
        emit(0xE121F003u); // MSR   cpsr_c, r3
        emit(0xE59C3000u); // LDR   r3, [r12]               (re-check [0380FFF8h])
        emit(0xE1130001u); // TST   r3, r1
        emit(EncodeBranch(kCondEq, pc, wait_loop)); // BEQ wait_loop
        emit(0xE1C33001u); // BIC   r3, r3, r1
        emit(0xE58C3000u); // STR   r3, [r12]

        const uint32_t done = pc;
        emit(0xE8BD5018u); // LDMFD sp!, {r3, r4, r12, lr}
        emit(0xE16FF003u); // MSR   spsr_cxsf, r3
        emit(0xE1B0F00Eu); // MOVS  pc, lr

        WriteWord(image, br_to_wait, EncodeBranch(kCondEq, br_to_wait, wait_loop));
        WriteWord(image, br_to_done, EncodeBranch(kCondEq, br_to_done, done));
    }

    return image;
}

uint32_t IntegerSqrt(uint32_t value) noexcept {
    uint32_t result = 0u;
    uint32_t bit = 1u << 30u;
    while (bit > value) {
        bit >>= 2u;
    }
    while (bit != 0u) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1u) + bit;
        } else {
            result >>= 1u;
        }
        bit >>= 2u;
    }
    return result;
}

uint16_t UpdateCrc16(uint16_t crc, uint8_t byte) noexcept {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
        const bool carry = (crc & 1u) != 0u;
        crc >>= 1u;
        if (carry) {
            crc ^= 0xA001u;
        }
    }
    return crc;
}

// Runs a game-provided ARM or Thumb callback function (SWI 12h/13h/15h) on the
// calling CPU until it returns to our built-in BIOS sentinel address.
bool InvokeCallback(
    arm::ArmCpu& cpu,
    uint32_t callback_addr,
    uint32_t sentinel_addr,
    uint32_t arg0,
    uint32_t arg1,
    uint32_t arg2,
    uint32_t& out_result,
    std::string& error) {
    arm::CpuState& state = cpu.state();
    const uint32_t saved_cpsr = state.cpsr;
    const std::array<uint32_t, 16> saved_r = state.r;

    const bool thumb = (callback_addr & 1u) != 0u;
    uint32_t call_cpsr = saved_cpsr | arm::kCpsrIrqDisableBit;
    if (thumb) {
        call_cpsr |= arm::kCpsrThumbBit;
    } else {
        call_cpsr &= ~arm::kCpsrThumbBit;
    }
    cpu.WriteCpsr(call_cpsr);
    cpu.SetThumbState(thumb);
    state.r[0] = arg0;
    state.r[1] = arg1;
    state.r[2] = arg2;
    state.r[14] = sentinel_addr;
    state.r[15] = thumb ? (callback_addr & ~1u) : (callback_addr & ~3u);

    constexpr uint32_t kMaxCallbackSteps = 200000u;
    for (uint32_t step = 0u; step < kMaxCallbackSteps; ++step) {
        if (state.r[15] == sentinel_addr) {
            out_result = state.r[0];
            state.r = saved_r;
            cpu.WriteCpsr(saved_cpsr);
            cpu.SetThumbState((saved_cpsr & arm::kCpsrThumbBit) != 0u);
            return true;
        }
        if (!cpu.Step(error)) {
            state.r = saved_r;
            cpu.WriteCpsr(saved_cpsr);
            cpu.SetThumbState((saved_cpsr & arm::kCpsrThumbBit) != 0u);
            return false;
        }
    }
    state.r = saved_r;
    cpu.WriteCpsr(saved_cpsr);
    cpu.SetThumbState((saved_cpsr & arm::kCpsrThumbBit) != 0u);
    error = "DS BIOS decompression callback exceeded step limit";
    return false;
}

struct StreamReader {
    arm::ArmCpu& cpu;
    arm::IBus& bus;
    uint32_t sentinel = 0u;
    uint32_t open_cb = 0u;
    uint32_t close_cb = 0u;
    uint32_t get8_cb = 0u;
    uint32_t get32_cb = 0u;
    uint32_t src = 0u;

    bool Open(uint32_t dst, uint32_t param, uint32_t& header, std::string& error) {
        if (open_cb != 0u) {
            if (!InvokeCallback(cpu, open_cb, sentinel, src, dst, param, header, error)) {
                return false;
            }
        } else {
            header = bus.Read32(src);
        }
        src += 4u;
        return true;
    }

    bool Close(uint32_t& result, std::string& error) {
        result = 0u;
        if (close_cb == 0u) {
            return true;
        }
        return InvokeCallback(cpu, close_cb, sentinel, src, 0u, 0u, result, error);
    }

    bool Read8(uint8_t& out, std::string& error) {
        if (get8_cb != 0u) {
            uint32_t val = 0u;
            if (!InvokeCallback(cpu, get8_cb, sentinel, src, 0u, 0u, val, error)) {
                return false;
            }
            out = static_cast<uint8_t>(val & 0xFFu);
        } else {
            out = bus.Read8(src);
        }
        ++src;
        return true;
    }

    bool Read32(uint32_t& out, std::string& error) {
        if (get32_cb != 0u) {
            if (!InvokeCallback(cpu, get32_cb, sentinel, src, 0u, 0u, out, error)) {
                return false;
            }
        } else {
            out = bus.Read32(src);
        }
        src += 4u;
        return true;
    }
};

StreamReader MakeCallbackReader(arm::ArmCpu& cpu, arm::IBus& bus, uint32_t sentinel, uint32_t src, uint32_t cb_struct) {
    StreamReader reader{cpu, bus, sentinel, 0u, 0u, 0u, 0u, src};
    if (cb_struct != 0u) {
        reader.open_cb = bus.Read32(cb_struct + 0x00u);
        reader.close_cb = bus.Read32(cb_struct + 0x04u);
        reader.get8_cb = bus.Read32(cb_struct + 0x08u);
        reader.get32_cb = bus.Read32(cb_struct + 0x10u);
    }
    return reader;
}

void ExecuteSoftReset(bool arm9, arm::ArmCpu& cpu, MemoryBus& bus) {
    arm::IBus& cpu_bus = arm9 ? bus.arm9() : bus.arm7();
    uint32_t zero_base = 0x0380FE00u;
    uint32_t sp_svc = 0x0380FFDCu;
    uint32_t sp_irq = 0x0380FFB0u;
    uint32_t sp_sys = 0x0380FF00u;
    uint32_t entry_addr = 0x027FFE34u;

    if (arm9) {
        const uint32_t dtcm_base = bus.cp15().dtcm_base();
        zero_base = dtcm_base + 0x3E00u;
        sp_svc = dtcm_base + 0x3FC0u;
        sp_irq = dtcm_base + 0x3FA0u;
        sp_sys = dtcm_base + 0x3EC0u;
        entry_addr = 0x027FFE24u;
    }

    for (uint32_t offset = 0u; offset < 0x200u; offset += 4u) {
        cpu_bus.Write32(zero_base + offset, 0u);
    }
    if (arm9) {
        bus.cp15().Write(0u, 1u, 0u, 0u, 0x00012078u);
        cpu.set_load_interworking(bus.cp15().load_interworking());
        bus.RefreshCpuMaps();
    }

    const uint32_t entry = cpu_bus.Read32(entry_addr);
    cpu.WriteSpsrForMode(arm::kCpuModeSupervisor, 0u);
    cpu.WriteSpsrForMode(arm::kCpuModeIrq, 0u);
    cpu.WriteCpsr(0xD3u); // SVC, IRQ/FIQ disabled
    cpu.state().r[13] = sp_svc;
    cpu.state().r[14] = 0u;
    cpu.WriteCpsr(0xD2u); // IRQ
    cpu.state().r[13] = sp_irq;
    cpu.state().r[14] = 0u;
    cpu.WriteCpsr(0xDFu); // System
    for (int i = 0; i <= 12; ++i) {
        cpu.state().r[i] = 0u;
    }
    cpu.state().r[13] = sp_sys;
    cpu.state().r[14] = entry;
    const bool thumb = (entry & 1u) != 0u;
    cpu.SetThumbState(thumb);
    cpu.state().r[15] = thumb ? (entry & ~1u) : (entry & ~3u);
}

void ExecuteDiv(arm::ArmCpu& cpu) {
    const int64_t num = static_cast<int64_t>(static_cast<int32_t>(cpu.state().r[0]));
    const int64_t den = static_cast<int64_t>(static_cast<int32_t>(cpu.state().r[1]));
    if (den == 0) {
        cpu.state().r[0] = num < 0 ? 1u : 0xFFFFFFFFu;
        cpu.state().r[1] = static_cast<uint32_t>(num);
        cpu.state().r[3] = 1u;
        return;
    }
    const int64_t quot = num / den;
    const int64_t rem = num % den;
    const int64_t abs_quot = quot < 0 ? -quot : quot;
    cpu.state().r[0] = static_cast<uint32_t>(quot);
    cpu.state().r[1] = static_cast<uint32_t>(rem);
    cpu.state().r[3] = static_cast<uint32_t>(abs_quot);
}

void ExecuteCpuSet(bool arm9, arm::ArmCpu& cpu, arm::IBus& bus) {
    const uint32_t source = cpu.state().r[0];
    const uint32_t destination = cpu.state().r[1];
    const uint32_t control = cpu.state().r[2];
    const uint32_t count = control & 0x001FFFFFu;
    if (count == 0u) {
        return;
    }
    const bool fill = (control & (1u << 24)) != 0u;
    const bool word_mode = (control & (1u << 26)) != 0u;

    // GBATEK "BIOS Memory Copy": NDS7 silently rejects sources reaching into BIOS area.
    if (!arm9) {
        const uint32_t byte_len = fill ? (word_mode ? 4u : 2u) : (count * (word_mode ? 4u : 2u));
        if (source < HleBios::kArm7ImageSize || source + byte_len < source) {
            return;
        }
    }

    if (word_mode) {
        const uint32_t src = source & ~3u;
        const uint32_t dst = destination & ~3u;
        if (fill) {
            const uint32_t value = bus.Read32(src);
            for (uint32_t i = 0u; i < count; ++i) {
                bus.Write32(dst + i * 4u, value);
            }
            return;
        }
        for (uint32_t i = 0u; i < count; ++i) {
            bus.Write32(dst + i * 4u, bus.Read32(src + i * 4u));
        }
        return;
    }

    const uint32_t src = source & ~1u;
    const uint32_t dst = destination & ~1u;
    if (fill) {
        const uint16_t value = bus.Read16(src);
        for (uint32_t i = 0u; i < count; ++i) {
            bus.Write16(dst + i * 2u, value);
        }
        return;
    }
    for (uint32_t i = 0u; i < count; ++i) {
        bus.Write16(dst + i * 2u, bus.Read16(src + i * 2u));
    }
}

void ExecuteGetCrc16(arm::ArmCpu& cpu, arm::IBus& bus) {
    uint16_t crc = static_cast<uint16_t>(cpu.state().r[0] & 0xFFFFu);
    const uint32_t start = cpu.state().r[1] & ~1u;
    const uint32_t length = cpu.state().r[2];
    uint16_t last_halfword = 0u;
    bool processed_any = false;
    for (uint32_t i = 0u; i + 1u < length; i += 2u) {
        const uint16_t hw = bus.Read16(start + i);
        crc = UpdateCrc16(crc, static_cast<uint8_t>(hw & 0xFFu));
        crc = UpdateCrc16(crc, static_cast<uint8_t>(hw >> 8u));
        last_halfword = hw;
        processed_any = true;
    }
    cpu.state().r[0] = crc;
    if (processed_any) {
        cpu.state().r[3] = last_halfword;
    }
}

void ExecuteBitUnPack(arm::ArmCpu& cpu, arm::IBus& bus) {
    const uint32_t src = cpu.state().r[0];
    uint32_t dst = cpu.state().r[1] & ~3u;
    const uint32_t info = cpu.state().r[2];
    const uint16_t src_len = bus.Read16(info + 0u);
    const uint8_t src_bits = bus.Read8(info + 2u);
    const uint8_t dst_bits = bus.Read8(info + 3u);
    const uint32_t offset_field = bus.Read32(info + 4u);
    const uint32_t data_offset = offset_field & 0x7FFFFFFFu;
    const bool zero_flag = (offset_field & 0x80000000u) != 0u;

    if ((src_bits != 1u && src_bits != 2u && src_bits != 4u && src_bits != 8u) ||
        (dst_bits != 1u && dst_bits != 2u && dst_bits != 4u && dst_bits != 8u && dst_bits != 16u && dst_bits != 32u)) {
        return;
    }

    const uint32_t src_mask = (1u << src_bits) - 1u;
    uint32_t out_word = 0u;
    uint32_t out_shift = 0u;
    for (uint32_t i = 0u; i < src_len; ++i) {
        const uint8_t byte = bus.Read8(src + i);
        for (uint32_t bit = 0u; bit < 8u; bit += src_bits) {
            uint32_t value = (byte >> bit) & src_mask;
            if (value != 0u || zero_flag) {
                value += data_offset;
            }
            out_word |= (value << out_shift);
            out_shift += dst_bits;
            if (out_shift >= 32u) {
                bus.Write32(dst, out_word);
                dst += 4u;
                out_word = 0u;
                out_shift = 0u;
            }
        }
    }
}

bool ExecuteLz77UnComp(bool write16, bool use_callbacks, arm::ArmCpu& cpu, arm::IBus& bus, uint32_t sentinel, std::string& error) {
    const uint32_t src = cpu.state().r[0];
    const uint32_t dst = cpu.state().r[1];
    const uint32_t param = cpu.state().r[2];
    const uint32_t cb_struct = use_callbacks ? cpu.state().r[3] : 0u;
    StreamReader reader = MakeCallbackReader(cpu, bus, sentinel, src, cb_struct);

    uint32_t header = 0u;
    if (!reader.Open(dst, param, header, error)) {
        return false;
    }
    if (use_callbacks && static_cast<int32_t>(header) < 0) {
        cpu.state().r[0] = header;
        return true;
    }
    const uint32_t output_size = header >> 8u;
    std::vector<uint8_t> output;
    output.reserve(output_size);

    while (output.size() < output_size) {
        uint8_t flags = 0u;
        if (!reader.Read8(flags, error)) {
            return false;
        }
        for (uint32_t bit = 0u; bit < 8u && output.size() < output_size; ++bit) {
            if ((flags & (0x80u >> bit)) == 0u) {
                uint8_t literal = 0u;
                if (!reader.Read8(literal, error)) {
                    return false;
                }
                output.push_back(literal);
            } else {
                uint8_t hi = 0u;
                uint8_t lo = 0u;
                if (!reader.Read8(hi, error) || !reader.Read8(lo, error)) {
                    return false;
                }
                const uint32_t length = static_cast<uint32_t>((hi >> 4u) + 3u);
                const uint32_t disp = ((static_cast<uint32_t>(hi & 0x0Fu) << 8u) | lo) + 1u;
                if (disp > output.size()) {
                    // Guard against malformed streams without crashing.
                    for (uint32_t i = 0u; i < length && output.size() < output_size; ++i) {
                        output.push_back(0u);
                    }
                    continue;
                }
                size_t copy_pos = output.size() - disp;
                for (uint32_t i = 0u; i < length && output.size() < output_size; ++i) {
                    output.push_back(output[copy_pos++]);
                }
            }
        }
    }

    if (!write16) {
        for (uint32_t i = 0u; i < output_size; ++i) {
            bus.Write8(dst + i, output[i]);
        }
    } else {
        uint32_t out_addr = dst & ~1u;
        for (uint32_t i = 0u; i < output_size; i += 2u) {
            const uint16_t lo = output[i];
            const uint16_t hi = (i + 1u < output_size) ? output[i + 1u] : 0u;
            bus.Write16(out_addr, static_cast<uint16_t>(lo | (hi << 8u)));
            out_addr += 2u;
        }
    }

    if (use_callbacks) {
        uint32_t close_res = 0u;
        if (!reader.Close(close_res, error)) {
            return false;
        }
        cpu.state().r[0] = static_cast<int32_t>(close_res) < 0 ? close_res : output_size;
    }
    return true;
}

bool ExecuteRlUnComp(bool write16, bool use_callbacks, arm::ArmCpu& cpu, arm::IBus& bus, uint32_t sentinel, std::string& error) {
    const uint32_t src = cpu.state().r[0];
    const uint32_t dst = cpu.state().r[1];
    const uint32_t param = cpu.state().r[2];
    const uint32_t cb_struct = use_callbacks ? cpu.state().r[3] : 0u;
    StreamReader reader = MakeCallbackReader(cpu, bus, sentinel, src, cb_struct);

    uint32_t header = 0u;
    if (!reader.Open(dst, param, header, error)) {
        return false;
    }
    if (use_callbacks && static_cast<int32_t>(header) < 0) {
        cpu.state().r[0] = header;
        return true;
    }
    const uint32_t output_size = header >> 8u;
    std::vector<uint8_t> output;
    output.reserve(output_size);

    while (output.size() < output_size) {
        uint8_t control = 0u;
        if (!reader.Read8(control, error)) {
            return false;
        }
        const bool compressed = (control & 0x80u) != 0u;
        const uint32_t count = static_cast<uint32_t>(control & 0x7Fu) + (compressed ? 3u : 1u);
        if (compressed) {
            uint8_t value = 0u;
            if (!reader.Read8(value, error)) {
                return false;
            }
            for (uint32_t i = 0u; i < count && output.size() < output_size; ++i) {
                output.push_back(value);
            }
        } else {
            for (uint32_t i = 0u; i < count && output.size() < output_size; ++i) {
                uint8_t value = 0u;
                if (!reader.Read8(value, error)) {
                    return false;
                }
                output.push_back(value);
            }
        }
    }

    if (!write16) {
        for (uint32_t i = 0u; i < output_size; ++i) {
            bus.Write8(dst + i, output[i]);
        }
    } else {
        uint32_t out_addr = dst & ~1u;
        for (uint32_t i = 0u; i < output_size; i += 2u) {
            const uint16_t lo = output[i];
            const uint16_t hi = (i + 1u < output_size) ? output[i + 1u] : 0u;
            bus.Write16(out_addr, static_cast<uint16_t>(lo | (hi << 8u)));
            out_addr += 2u;
        }
    }

    if (use_callbacks) {
        uint32_t close_res = 0u;
        if (!reader.Close(close_res, error)) {
            return false;
        }
        cpu.state().r[0] = static_cast<int32_t>(close_res) < 0 ? close_res : output_size;
    }
    return true;
}

bool ExecuteHuffUnComp(arm::ArmCpu& cpu, arm::IBus& bus, uint32_t sentinel, std::string& error) {
    const uint32_t src = cpu.state().r[0];
    uint32_t dst = cpu.state().r[1] & ~3u;
    const uint32_t temp_buf = cpu.state().r[2];
    const uint32_t cb_struct = cpu.state().r[3];
    StreamReader reader = MakeCallbackReader(cpu, bus, sentinel, src, cb_struct);

    uint32_t header = 0u;
    if (!reader.Open(dst, temp_buf, header, error)) {
        return false;
    }
    if (static_cast<int32_t>(header) < 0) {
        cpu.state().r[0] = header;
        return true;
    }

    const uint32_t data_bits = header & 0x0Fu;
    const uint32_t output_size = header >> 8u;
    if (output_size == 0u || (data_bits != 4u && data_bits != 8u)) {
        uint32_t close_res = 0u;
        if (!reader.Close(close_res, error)) {
            return false;
        }
        cpu.state().r[0] = static_cast<int32_t>(close_res) < 0 ? close_res : 0u;
        return true;
    }

    uint8_t tree_size_byte = 0u;
    if (!reader.Read8(tree_size_byte, error)) {
        return false;
    }
    const uint32_t tree_bytes = (static_cast<uint32_t>(tree_size_byte) + 1u) * 2u;
    std::array<uint8_t, 512> tree{};
    tree[0] = tree_size_byte;
    for (uint32_t i = 1u; i < tree_bytes; ++i) {
        if (!reader.Read8(tree[i], error)) {
            return false;
        }
    }

    const uint32_t data_mask = (1u << data_bits) - 1u;
    uint32_t written = 0u;
    uint32_t out_word = 0u;
    uint32_t out_shift = 0u;
    uint32_t node_pos = 1u; // Root node follows tree_size_byte.

    while (written < output_size) {
        uint32_t bits = 0u;
        if (!reader.Read32(bits, error)) {
            return false;
        }
        for (int b = 31; b >= 0 && written < output_size; --b) {
            const uint32_t bit = (bits >> static_cast<uint32_t>(b)) & 1u;
            const uint8_t node = tree[node_pos];
            const bool is_data = (node & (bit != 0u ? 0x40u : 0x80u)) != 0u;
            const uint32_t offset = node & 0x3Fu;
            const uint32_t next_pos = (node_pos & ~1u) + offset * 2u + 2u + bit;
            if (next_pos >= tree_bytes) {
                written = output_size; // Malformed tree; stop cleanly.
                break;
            }
            if (is_data) {
                out_word |= (static_cast<uint32_t>(tree[next_pos]) & data_mask) << out_shift;
                out_shift += data_bits;
                if (out_shift >= 32u) {
                    bus.Write32(dst, out_word);
                    dst += 4u;
                    written += 4u;
                    out_word = 0u;
                    out_shift = 0u;
                }
                node_pos = 1u;
            } else {
                node_pos = next_pos;
            }
        }
    }

    uint32_t close_res = 0u;
    if (!reader.Close(close_res, error)) {
        return false;
    }
    cpu.state().r[0] = static_cast<int32_t>(close_res) < 0 ? close_res : output_size;
    return true;
}

void ExecuteDiffUnFilter(bool wide16, arm::ArmCpu& cpu, arm::IBus& bus) {
    const uint32_t src = cpu.state().r[0];
    const uint32_t dst = cpu.state().r[1];
    const uint32_t header = bus.Read32(src);
    const uint32_t size = header >> 8u;
    if (!wide16) {
        uint8_t acc = 0u;
        for (uint32_t i = 0u; i < size; ++i) {
            acc = static_cast<uint8_t>(acc + bus.Read8(src + 4u + i));
            bus.Write8(dst + i, acc);
        }
        return;
    }
    uint16_t acc = 0u;
    for (uint32_t i = 0u; i + 1u < size; i += 2u) {
        acc = static_cast<uint16_t>(acc + bus.Read16(src + 4u + i));
        bus.Write16(dst + i, acc);
    }
}

uint32_t SineTableLookup(uint32_t index) noexcept {
    // GBATEK: index 0..3Fh -> 0000h..7FF5h (SIN(0 .. 88.6 degrees) * 8000h).
    constexpr double kPi = 3.14159265358979323846;
    const uint32_t clamped = std::min(index, 0x3Fu);
    return static_cast<uint32_t>(std::lround(std::sin(static_cast<double>(clamped) * kPi / 128.0) * 32767.0));
}

uint32_t PitchTableLookup(uint32_t index) noexcept {
    // GBATEK: index 0..2FFh -> 0000h..FF8Ah (unsigned); 768 steps per octave.
    const uint32_t clamped = std::min(index, 0x2FFu);
    return static_cast<uint32_t>(std::lround((std::exp2(static_cast<double>(clamped) / 768.0) - 1.0) * 65536.0));
}

uint32_t VolumeTableLookup(uint32_t index) noexcept {
    // GBATEK: index 0..2D3h -> 00h..7Fh (unsigned); -72.3 dB to 0.0 dB in 0.1 dB steps. The value goes with a
    // SOUNDxCNT volume divider: below -24, -12 and -6 dB it's scaled up for /16, /4 and /2, so quiet
    // sounds keep their precision. Ranges and rounding measured by calling SWI 1Ch on a console BIOS.
    const uint32_t clamped = std::min(index, 0x2D3u);
    const double divider = clamped < 483u ? 16.0 : clamped < 603u ? 4.0 : clamped < 663u ? 2.0 : 1.0;
    const double linear = std::pow(10.0, (static_cast<double>(clamped) - 723.0) / 200.0);
    const long volume = std::lround(linear * divider * 128.0);
    return static_cast<uint32_t>(volume >= 127 ? volume - 1 : volume);
}

} // namespace

const uint8_t* HleBios::Arm9Image() noexcept {
    static const auto kImage = BuildArm9Image();
    return kImage.data();
}

const uint8_t* HleBios::Arm7Image() noexcept {
    static const auto kImage = BuildArm7Image();
    return kImage.data();
}

bool HleBios::HandleSwi(
    bool arm9,
    arm::ArmCpu& cpu,
    MemoryBus& bus,
    uint8_t swi_imm,
    uint32_t next_pc,
    bool from_thumb,
    std::string& error) {
    arm::IBus& cpu_bus = arm9 ? bus.arm9() : bus.arm7();
    const uint32_t bios_base = arm9 ? MemoryBus::kArm9BiosBase : 0u;

    // GBATEK "BIOS Functions": in ARM state only bits 16-23 of the SWI comment are used
    // (SWI NN*10000h); in Thumb state bits 0-7 (SWI NN) are used.
    const uint8_t swi = from_thumb
        ? swi_imm
        : static_cast<uint8_t>((cpu_bus.Read32(next_pc - 4u) >> 16u) & 0xFFu);

    // Wait/halt routines execute inside the built-in BIOS ROM so the other CPU, timers,
    // LCD, and IRQs continue running normally while this CPU waits.
    switch (swi) {
    case 0x00u: // SoftReset (NDS7/NDS9)
        ExecuteSoftReset(arm9, cpu, bus);
        return true;
    case 0x03u: // WaitByLoop (NDS7/NDS9)
        cpu.EnterException(arm::kCpuModeSupervisor, bios_base + kWaitByLoopOffset, false, next_pc, true);
        return true;
    case 0x04u: // IntrWait (NDS7/NDS9)
        cpu.EnterException(arm::kCpuModeSupervisor, bios_base + kIntrWaitOffset, false, next_pc, true);
        return true;
    case 0x05u: // VBlankIntrWait (NDS7/NDS9): sets r0=1, r1=1 and runs IntrWait.
        cpu.state().r[0] = 1u;
        cpu.state().r[1] = 1u;
        cpu.EnterException(arm::kCpuModeSupervisor, bios_base + kIntrWaitOffset, false, next_pc, true);
        return true;
    case 0x06u: // Halt (NDS7/NDS9)
        cpu.EnterException(arm::kCpuModeSupervisor, bios_base + kHaltOffset, false, next_pc, true);
        return true;
    case 0x07u: // Sleep (NDS7 only)
        if (arm9) {
            error = "Unsupported ARM9 BIOS SWI: 0x07";
            return false;
        }
        cpu.EnterException(arm::kCpuModeSupervisor, bios_base + kSleepOffset, false, next_pc, true);
        return true;
    case 0x1Fu: // CustomHalt (NDS7) / CustomPost (NDS9)
        if (!arm9) {
            cpu.EnterException(arm::kCpuModeSupervisor, bios_base + kCustomHaltOffset, false, next_pc, true);
            return true;
        }
        cpu_bus.Write32(0x04000300u, cpu.state().r[0]);
        cpu.state().r[15] = next_pc & (from_thumb ? ~1u : ~3u);
        return true;
    default:
        break;
    }

    const uint32_t sentinel = bios_base + kCallbackReturnOffset;
    bool handled = true;
    switch (swi) {
    case 0x08u: // SoundBias (NDS7 only)
        if (arm9) {
            handled = false;
            break;
        }
        {
            const uint16_t current = cpu_bus.Read16(0x04000504u);
            const uint16_t target = cpu.state().r[0] == 0u ? 0x0000u : 0x0200u;
            cpu_bus.Write16(0x04000504u, static_cast<uint16_t>((current & ~0x03FFu) | target));
        }
        break;
    case 0x09u: // Div (NDS7/NDS9)
        ExecuteDiv(cpu);
        break;
    case 0x0Bu: // CpuSet (NDS7/NDS9)
        ExecuteCpuSet(arm9, cpu, cpu_bus);
        break;
    case 0x0Cu: { // CpuFastSet (NDS7/NDS9)
        const uint32_t count = cpu.state().r[2] & 0x001FFFFFu;
        const uint32_t source = cpu.state().r[0];
        const uint32_t bytes = (cpu.state().r[2] & (1u << 24u)) ? 4u : count * 4u;
        if (count != 0u && (arm9 || (source >= HleBios::kArm7ImageSize && source + bytes >= source))) {
            cpu.EnterException(arm::kCpuModeSupervisor, bios_base + kCpuFastSetOffset, false, next_pc, true);
            return true;
        }
        break;
    }
    case 0x0Du: // Sqrt (NDS7/NDS9)
        cpu.state().r[0] = IntegerSqrt(cpu.state().r[0]);
        break;
    case 0x0Eu: // GetCRC16 (NDS7/NDS9)
        ExecuteGetCrc16(cpu, cpu_bus);
        break;
    case 0x0Fu: // IsDebugger (NDS7/NDS9): retail 4 MiB console returns 0.
        cpu_bus.Write16(arm9 ? 0x027FFFF8u : 0x027FFFFAu, 0u);
        cpu.state().r[0] = 0u;
        break;
    case 0x10u: // BitUnPack (NDS7/NDS9)
        ExecuteBitUnPack(cpu, cpu_bus);
        break;
    case 0x11u: // LZ77UnCompReadNormalWrite8bit (NDS7/NDS9)
        handled = ExecuteLz77UnComp(false, false, cpu, cpu_bus, sentinel, error);
        break;
    case 0x12u: // LZ77UnCompReadByCallbackWrite16bit (NDS7/NDS9)
        handled = ExecuteLz77UnComp(true, true, cpu, cpu_bus, sentinel, error);
        break;
    case 0x13u: // HuffUnCompReadByCallback (NDS7/NDS9)
        handled = ExecuteHuffUnComp(cpu, cpu_bus, sentinel, error);
        break;
    case 0x14u: // RLUnCompReadNormalWrite8bit (NDS7/NDS9)
        handled = ExecuteRlUnComp(false, false, cpu, cpu_bus, sentinel, error);
        break;
    case 0x15u: // RLUnCompReadByCallbackWrite16bit (NDS7/NDS9)
        handled = ExecuteRlUnComp(true, true, cpu, cpu_bus, sentinel, error);
        break;
    case 0x16u: // Diff8bitUnFilterWrite8bit (NDS9 only)
        if (!arm9) {
            handled = false;
            break;
        }
        ExecuteDiffUnFilter(false, cpu, cpu_bus);
        break;
    case 0x18u: // Diff16bitUnFilter (NDS9 only)
        if (!arm9) {
            handled = false;
            break;
        }
        ExecuteDiffUnFilter(true, cpu, cpu_bus);
        break;
    case 0x1Au: // GetSineTable (NDS7 only)
        if (arm9) {
            handled = false;
            break;
        }
        cpu.state().r[0] = SineTableLookup(cpu.state().r[0]);
        break;
    case 0x1Bu: // GetPitchTable (NDS7 only)
        if (arm9) {
            handled = false;
            break;
        }
        cpu.state().r[0] = PitchTableLookup(cpu.state().r[0]);
        break;
    case 0x1Cu: // GetVolumeTable (NDS7 only)
        if (arm9) {
            handled = false;
            break;
        }
        cpu.state().r[0] = VolumeTableLookup(cpu.state().r[0]);
        break;
    case 0x17u: // nothing on the ARM7: a BIOS returns at once
        handled = !arm9;
        break;
    case 0x1Du: // GetBootProcs (NDS7 only): where a BIOS keeps the code that starts a cartridge, scrambled (GBATEK)
        if (arm9) {
            handled = false;
            break;
        }
        // As a BIOS file answers. Only the DS menu uses that code, it refuses to run in a game, and the menu needs the file anyway.
        cpu.state().r[0] = 0x0A2Eu;
        cpu.state().r[1] = 0x2C3Cu;
        cpu.state().r[3] = 0x05FFu;
        break;
    default:
        handled = false;
        break;
    }

    if (!handled) {
        if (error.empty()) { // a console hangs on every other number (tried with BIOS files): say so instead of a frozen picture
            error = std::string("Unsupported ") + (arm9 ? "ARM9" : "ARM7") + " DS BIOS SWI: " +
                std::to_string(static_cast<unsigned>(swi));
        }
        return false;
    }

    cpu.state().r[15] = next_pc & (from_thumb ? ~1u : ~3u);
    return true;
}

} // namespace emugbds::inds
