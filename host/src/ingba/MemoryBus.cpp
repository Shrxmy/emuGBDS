#include "emugbds/ingba/MemoryBus.h"
#include "emugbds/arm/ArmCpu.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/ingba/Core.h"
#include "emugbds/ingba/MemoryConstants.h"
#include "emugbds/ingba/VideoConstants.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <limits>

namespace emugbds::ingba {
namespace {

// Timer prescalers 1/64/256/1024 as shifts.
constexpr std::array<uint32_t, 4u> kPrescalerShifts = {0u, 6u, 8u, 10u};

// Runs from the clock, not from the timer below. Timer 0 has none below, so its count-up bit does nothing (GBATEK).
constexpr bool CountsCycles(uint32_t timer, uint16_t control) {
    return (control & 0x0080u) != 0u && (timer == 0u || (control & 0x0004u) == 0u);
}

// Readable bits of 4000060h-4000081h; lengths, frequencies and trigger bits are write-only (GBATEK).
constexpr std::array<uint8_t, 0x22u> kPsgReadMask = {
    0x7Fu, 0x00u, 0xC0u, 0xFFu, 0x00u, 0x40u, 0x00u, 0x00u, // NR10, NR11/12, NR13/14
    0xC0u, 0xFFu, 0x00u, 0x00u, 0x00u, 0x40u, 0x00u, 0x00u, // NR21/22, NR23/24
    0xE0u, 0x00u, 0x00u, 0xE0u, 0x00u, 0x40u, 0x00u, 0x00u, // NR30, NR31/32, NR33/34
    0x00u, 0xFFu, 0x00u, 0x00u, 0xFFu, 0x40u, 0x00u, 0x00u, // NR41/42, NR43/44
    0x77u, 0xFFu};                                          // NR50/51

// Readable bits of every I/O halfword (GBATEK "GBA I/O Map"); 0 = write-only or unused.
constexpr std::array<uint16_t, 0x200u> BuildIoReadMask() {
    std::array<uint16_t, 0x200u> mask{};
    const auto set = [&mask](uint32_t first, uint32_t last, uint16_t bits) {
        for (uint32_t offset = first; offset <= last; offset += 2u) {
            mask[offset / 2u] = bits;
        }
    };
    set(0x000u, 0x006u, 0xFFFFu); // DISPCNT, green swap, DISPSTAT, VCOUNT
    set(0x008u, 0x00Au, 0xDFFFu); // BG0CNT, BG1CNT
    set(0x00Cu, 0x00Eu, 0xFFFFu); // BG2CNT, BG3CNT
    set(0x048u, 0x04Au, 0x3F3Fu); // WININ, WINOUT
    set(0x050u, 0x050u, 0x3FFFu); // BLDCNT
    set(0x052u, 0x052u, 0x1F1Fu); // BLDALPHA
    set(0x060u, 0x064u, 0xFFFFu); // PSG channels; kPsgReadMask has their bits
    set(0x068u, 0x068u, 0xFFFFu);
    set(0x06Cu, 0x06Cu, 0xFFFFu);
    set(0x070u, 0x074u, 0xFFFFu);
    set(0x078u, 0x078u, 0xFFFFu);
    set(0x07Cu, 0x07Cu, 0xFFFFu);
    set(0x080u, 0x080u, 0xFFFFu);
    set(0x082u, 0x082u, 0x770Fu); // SOUNDCNT_H
    set(0x084u, 0x084u, 0x008Fu); // SOUNDCNT_X
    set(0x088u, 0x088u, 0xC3FEu); // SOUNDBIAS
    set(0x090u, 0x09Eu, 0xFFFFu); // wave RAM
    set(0x0BAu, 0x0BAu, 0xF7E0u); // DMA0CNT_H-DMA3CNT_H
    set(0x0C6u, 0x0C6u, 0xF7E0u);
    set(0x0D2u, 0x0D2u, 0xF7E0u);
    set(0x0DEu, 0x0DEu, 0xFFE0u);
    set(0x100u, 0x10Eu, 0xFFFFu); // timers
    set(0x120u, 0x12Au, 0xFFFFu); // SIO
    set(0x130u, 0x130u, 0x03FFu); // KEYINPUT
    set(0x132u, 0x132u, 0xC3FFu); // KEYCNT
    set(0x134u, 0x134u, 0xFFFFu); // RCNT
    set(0x140u, 0x140u, 0xFFFFu); // JOYCNT
    set(0x150u, 0x158u, 0xFFFFu); // JOY_RECV, JOY_TRANS, JOYSTAT
    set(0x200u, 0x202u, 0x3FFFu); // IE, IF
    set(0x204u, 0x204u, 0xFFFFu); // WAITCNT
    set(0x208u, 0x208u, 0x0001u); // IME
    set(0x300u, 0x300u, 0x00FFu); // POSTFLG; HALTCNT is write-only
    return mask;
}
constexpr std::array<uint16_t, 0x200u> kIoReadMask = BuildIoReadMask();
constexpr uint16_t kKeypadInterrupt = 1u << 12;
constexpr uint32_t kInterruptDelay = 3u; // from a flag in IF to the CPU's interrupt line
constexpr uint32_t kTimerWriteDelay = 1u; // nba-emu hw-test timer/start-stop and timer/reload
constexpr uint32_t kTimerStartDelay = 2u;

// Without a BIOS file, most calls are emulated in Core and interrupts run this: the IRQ entry and exit
// that GBATEK documents ("BIOS Interrupt handling"), at its real addresses, so the handler sees the
// usual registers and stack and protected reads return the usual opcodes.
// The two copy calls run here too. A big one takes many lines on a console, interrupts and H-Blank DMA cut into it, and
// games count on that. mGBA's built-in BIOS does it this way as well; the code is our own, timed against a real BIOS.
// A save state may be in the middle of this: code that is here must stay at its address. Add behind it.
std::vector<uint8_t> HleBiosImage() {
    std::vector<uint8_t> image(kBiosSize, 0u);
    const auto word = [&image](uint32_t address, uint32_t value) { std::memcpy(&image[address], &value, sizeof(value)); };
    word(0x018u, 0xEA000042u); // b      128h
    word(0x128u, 0xE92D500Fu); // stmfd  r13!,r0-r3,r12,r14
    word(0x12Cu, 0xE3A00301u); // mov    r0,4000000h
    word(0x130u, 0xE28FE000u); // add    r14,r15,0h
    word(0x134u, 0xE510F004u); // ldr    r15,[r0,-4h]
    word(0x138u, 0xE8BD500Fu); // ldmfd  r13!,r0-r3,r12,r14
    word(0x13Cu, 0xE25EF004u); // subs   r15,r14,4h
    word(0x144u, 0xE55EC002u); // only ever prefetched: what BIOS reads return after an interrupt
    const auto code = [&word](uint32_t address, std::initializer_list<uint32_t> opcodes) {
        for (const uint32_t opcode : opcodes) {
            word(address, opcode);
            address += 4u;
        }
    };
    // Older save states may be in here; calls begin at kHleCallAddress now. The way out is still this one.
    code(0x154u, {
        0xE14FB000u, // mrs    r11,spsr
        0xE92D0800u, // stmfd  r13!,{r11}
        0xE20BB080u, // and    r11,r11,80h
        0xE38BB01Fu, // orr    r11,r11,1Fh
        0xE121F00Bu, // msr    cpsr_c,r11       ; system mode, interrupts as the caller had them
        0xE92D4004u, // stmfd  r13!,{r2,r14}
        0xEB000060u, // bl     2F4h
        0xE8BD4004u, // ldmfd  r13!,{r2,r14}
        0xE3A0C0D3u, // mov    r12,0D3h
        0xE121F00Cu, // msr    cpsr_c,r12
        0xE8BD0800u, // ldmfd  r13!,{r11}
        0xE16FF00Bu, // msr    spsr,r11
        0xE8BD5800u, // ldmfd  r13!,{r11,r12,r14}
        0xE1B0F00Eu, // movs   r15,r14          ; at 188h, as in a real one
    });
    word(0x190u, 0xE3A02004u); // only ever prefetched: what BIOS reads return after a call
    code(0x200u, {
        0xE35C0000u, // cmp    r12,0
        0xCA000037u, // bgt    wait
        0xE1A03582u, // mov    r3,r2,lsl 11     ; the count, on top
        0xBA000020u, // blt    fast
        0xE3120301u, // tst    r2,4000000h
        0x1A000010u, // bne    words
        0xE3A0B000u, // mov    r11,0            ; CpuSet leaves r0 and r1 alone for halfwords only
        0xE3120401u, // tst    r2,1000000h
        0x1A000006u, // bne    fill16
        0xE190C0BBu, // ldrh   r12,[r0,r11]     ; copy16
        0xE181C0BBu, // strh   r12,[r1,r11]
        0xE28BB002u, // add    r11,r11,2
        0xE2433B02u, // sub    r3,r3,800h
        0xE3530000u, // cmp    r3,0
        0x1AFFFFF9u, // bne    copy16
        0xE12FFF1Eu, // bx     r14
        0xE1D0C0B0u, // ldrh   r12,[r0]         ; fill16
        0xE181C0BBu, // strh   r12,[r1,r11]
        0xE28BB002u, // add    r11,r11,2
        0xE2433B02u, // sub    r3,r3,800h
        0xE3530000u, // cmp    r3,0
        0x1AFFFFFAu, // bne    fill16+4
        0xE12FFF1Eu, // bx     r14
        0xE3120401u, // tst    r2,1000000h      ; words
        0x1A000005u, // bne    fill32
        0xE8B01000u, // ldmia  r0!,{r12}        ; copy32
        0xE8A11000u, // stmia  r1!,{r12}
        0xE2433B02u, // sub    r3,r3,800h
        0xE3530000u, // cmp    r3,0
        0x1AFFFFFAu, // bne    copy32
        0xE12FFF1Eu, // bx     r14
        0xE590C000u, // ldr    r12,[r0]         ; fill32
        0xE8A11000u, // stmia  r1!,{r12}
        0xE2433B02u, // sub    r3,r3,800h
        0xE3530000u, // cmp    r3,0
        0x1AFFFFFBu, // bne    fill32+4
        0xE12FFF1Eu, // bx     r14
        0xE92D07F0u, // stmfd  r13!,{r4-r10}    ; fast: 8 words at a time
        0xE3120401u, // tst    r2,1000000h
        0x1A000004u, // bne    fastfill
        0xE8B017F0u, // ldmia  r0!,{r4-r10,r12} ; fastcopy
        0xE8A117F0u, // stmia  r1!,{r4-r10,r12}
        0xE2533901u, // subs   r3,r3,4000h
        0x8AFFFFFBu, // bhi    fastcopy
        0xEA00000Au, // b      done
        0xE5904000u, // ldr    r4,[r0]          ; fastfill
        0xE1A05004u, // mov    r5,r4
        0xE1A06004u, // mov    r6,r4
        0xE1A07004u, // mov    r7,r4
        0xE1A08004u, // mov    r8,r4
        0xE1A09004u, // mov    r9,r4
        0xE1A0A004u, // mov    r10,r4
        0xE1A0C004u, // mov    r12,r4
        0xE8A117F0u, // stmia  r1!,{r4-r10,r12}
        0xE2533901u, // subs   r3,r3,4000h
        0x8AFFFFFCu, // bhi    fastfill+20h
        0xE8BD07F0u, // ldmfd  r13!,{r4-r10}    ; done
        0xE12FFF1Eu, // bx     r14
        0xE25CC001u, // subs   r12,r12,1        ; wait
        0x1AFFFFFDu, // bne    wait
        0xE12FFF1Eu, // bx     r14
    });
    // For those older states too: about how long a console's BIOS takes to get to the first word of a copy.
    code(0x2F4u, {
        0xE35C0000u, // cmp    r12,0
        0xCAFFFFC0u, // bgt    200h
        0xA3A0300Bu, // movge  r3,0Bh           ; CpuSet
        0xB3A03006u, // movlt  r3,6             ; CpuFastSet
        0xE2533001u, // subs   r3,r3,1
        0x1AFFFFFDu, // bne    .-4
        0xEAFFFFBBu, // b      200h
    });
    word(kHleMusicPlayerAddress, 0x4770DF20u); // Thumb: swi 20h / bx r14
    // IntrWait as GBATEK describes it, entered and left like the calls above. It sleeps at least once unless r0 says
    // that an old flag will do.
    code(kHleIntrWaitAddress, {
        0xE14FB000u, // mrs    r11,spsr
        0xE92D0800u, // stmfd  r13!,{r11}
        0xE20BB080u, // and    r11,r11,80h
        0xE38BB01Fu, // orr    r11,r11,1Fh
        0xE121F00Bu, // msr    cpsr_c,r11
        0xE92D4004u, // stmfd  r13!,{r2,r14}
        0xE3A0C301u, // mov    r12,4000000h
        0xEB000008u, // bl     check
        0x0A000001u, // beq    halt
        0xE3100001u, // tst    r0,1
        0x0A000003u, // beq    done
        0xE5CCC301u, // strb   r12,[r12,301h]   ; halt: HALTCNT
        0xEAFFFFFFu, // b      .+4              ; a console's BIOS takes 3 cycles longer
        0xEB000002u, // bl     check
        0x0AFFFFFBu, // beq    halt
        0xE3A0EF5Cu, // mov    r14,170h         ; done: the way out is the one above
        0xE12FFF1Eu, // bx     r14
        0xE5CCC208u, // strb   r12,[r12,208h]   ; check: IME off, or the handler could add a flag in between
        0xE15C20B8u, // ldrh   r2,[r12,-8h]     ; the flags at 3007FF8h, which IWRAM repeats here
        0xE1120001u, // tst    r2,r1
        0x11C22001u, // bicne  r2,r2,r1
        0x114C20B8u, // strneh r2,[r12,-8h]
        0xE3A02001u, // mov    r2,1
        0xE5CC2208u, // strb   r2,[r12,208h]
        0xE12FFF1Eu, // bx     r14
    });
    // Core::RunInBios comes here in supervisor mode with r11, r12 and r14 on the stack, and in r12 what to do. For a copy,
    // r3 is how long to wait first.
    code(kHleCallAddress, {
        0xE1A00000u, // nop
        0xE1A00000u, // nop
        0xE1A00000u, // nop
        0xE55EB002u, // ldrb   r11,[r14,-2]     ; a console gets the number of the call here, faster from IWRAM than from ROM
        0xE14FB000u, // mrs    r11,spsr
        0xE92D0800u, // stmfd  r13!,{r11}
        0xE20BB080u, // and    r11,r11,80h
        0xE38BB01Fu, // orr    r11,r11,1Fh
        0xE121F00Bu, // msr    cpsr_c,r11       ; system mode, interrupts as the caller had them
        0xE92D4004u, // stmfd  r13!,{r2,r14}
        0xE3A0EF5Cu, // mov    r14,170h
        0xE35C0000u, // cmp    r12,0
        0xCAFFFF72u, // bgt    200h
        0x03A0ED12u, // moveq  r14,480h
        0xE2533001u, // subs   r3,r3,1
        0x1AFFFFFDu, // bne    .-4
        0xEAFFFF6Eu, // b      200h
    });
    code(0x480u, { // a console's CpuSet takes 11 cycles longer after the last unit (nba-emu's hw-test haltcnt)
        0xE3A0C002u, // mov    r12,2
        0xE25CC001u, // subs   r12,r12,1
        0x1AFFFFFDu, // bne    .-4
        0xE1A00000u, // nop
        0xEAFFFF36u, // b      170h
    });
    code(kHleHaltAddress, { // r12 is what to write
        0xE55EB002u, // ldrb   r11,[r14,-2]
        0xE14FB000u, // mrs    r11,spsr
        0xE92D0800u, // stmfd  r13!,{r11}
        0xE20BB080u, // and    r11,r11,80h
        0xE38BB01Fu, // orr    r11,r11,1Fh
        0xE121F00Bu, // msr    cpsr_c,r11
        0xE92D4004u, // stmfd  r13!,{r2,r14}
        0xE3A0EF5Cu, // mov    r14,170h
        0xE3A0B004u, // mov    r11,4            ; a console takes 18 cycles longer to get here
        0xE25BB001u, // subs   r11,r11,1
        0x1AFFFFFDu, // bne    .-4
        0xEAFFFFFFu, // b      .+4
        0xE3A0B301u, // mov    r11,4000000h
        0xE5CBC301u, // strb   r12,[r11,301h]
        0xE12FFF1Eu, // bx     r14
    });
    return image;
}

} // namespace

bool MemoryBus::LoadBios(const std::filesystem::path& bios_path, std::string& error) {
    std::vector<uint8_t> bios_image;
    if (!core::ReadWholeFile(bios_path, bios_image, error, 1u, core::kMaxBiosSize)) {
        return false;
    }
    if (bios_image.size() != kBiosSize) {
        error = "GBA BIOS must be exactly 16 KiB: " + bios_path.u8string();
        return false;
    }

    bios_file_ = std::move(bios_image);
    UseBiosFile(true);
    if (ewram_.empty()) {
        ewram_.assign(kEwramSize, 0);
    }
    if (iwram_.empty()) {
        iwram_.assign(kIwramSize, 0);
    }
    RefreshFastPages();
    return true;
}


void MemoryBus::UseBiosFile(bool use) {
    bios_loaded_ = use && !bios_file_.empty();
    bios_ = bios_loaded_ ? bios_file_ : HleBiosImage();
}


bool MemoryBus::LoadRom(const std::filesystem::path& rom_path, std::string& error) {
    core::RomImage rom_image;
    if (!rom_image.Load(rom_path, error)) {
        return false;
    }

    std::filesystem::path save_path = rom_path;
    save_path.replace_extension(".sav");
    Backup backup; // the running game keeps its save chip if this load fails
    if (!backup.Load(Backup::Detect(rom_image), save_path, error)) {
        return false;
    }
    backup_ = std::move(backup);
    rom_image.ReleasePages(); // looking for the save chip read all of it
    rom_ = std::move(rom_image);
    rtc_.Load(save_path.replace_extension(".rtc"));
    solar_ = {};
    gyro_ = {};
    tilt_ = {};
    gpio_data_ = 0u;
    rumble_latched_ = false;
    gpio_direction_ = 0u;
    gpio_control_ = 0u;
    apu_.Reset();
    timers_synced_ = now_;
    RefreshTimerEvent();
    if (ewram_.empty()) {
        ewram_.assign(kEwramSize, 0);
    }
    if (iwram_.empty()) {
        iwram_.assign(kIwramSize, 0);
    }
    RefreshFastPages();
    return true;
}


void MemoryBus::ApplyKeyInputMasks(uint32_t press_mask, uint32_t release_mask) noexcept {
    const uint16_t press = static_cast<uint16_t>(press_mask & 0x03FFu);
    const uint16_t release = static_cast<uint16_t>(release_mask & 0x03FFu);
    const bool before = KeyCombinationHeld();
    keyinput_state_ = static_cast<uint16_t>((keyinput_state_ & ~press) | release);
    keyinput_state_ &= 0x03FFu;
    if (!before && KeyCombinationHeld()) {
        SetInterruptRequest(kKeypadInterrupt);
    }
}


// GBATEK 4000132h: bit 14 enables the IRQ, bit 15 asks for all selected buttons instead of any.
bool MemoryBus::KeyCombinationHeld() const noexcept {
    const uint32_t keycnt = Io16(kKeyCntAddress);
    const uint32_t selected = keycnt & 0x3FFu;
    const uint32_t pressed = ~static_cast<uint32_t>(keyinput_state_) & selected;
    return (keycnt & 0x4000u) != 0u && pressed != 0u && ((keycnt & 0x8000u) == 0u || pressed == selected);
}


void MemoryBus::WriteKeyCnt(uint16_t value) noexcept {
    const bool before = KeyCombinationHeld();
    WriteIo16Direct(kKeyCntAddress, value);
    if (!before && KeyCombinationHeld()) {
        SetInterruptRequest(kKeypadInterrupt);
    }
}


void MemoryBus::SetLcdStatus(uint16_t vcount, bool vblank, bool hblank, bool vcounter_match) noexcept {
    const uint32_t dispstat_lo = kDispStatAddress - kIoBase;
    const uint32_t dispstat_hi = dispstat_lo + 1u;
    const uint32_t vcount_lo = kVCountAddress - kIoBase;
    const uint32_t vcount_hi = vcount_lo + 1u;

    uint16_t dispstat = static_cast<uint16_t>(io_[dispstat_lo] | (static_cast<uint16_t>(io_[dispstat_hi]) << 8u));
    dispstat &= static_cast<uint16_t>(~(kDispStatVBlank | kDispStatHBlank | kDispStatVCounter));
    if (vblank) {
        dispstat |= kDispStatVBlank;
    }
    if (hblank) {
        dispstat |= kDispStatHBlank;
    }
    if (vcounter_match) {
        dispstat |= kDispStatVCounter;
    }

    io_[dispstat_lo] = static_cast<uint8_t>(dispstat & 0xFFu);
    io_[dispstat_hi] = static_cast<uint8_t>((dispstat >> 8u) & 0xFFu);
    io_[vcount_lo] = static_cast<uint8_t>(vcount & 0xFFu);
    io_[vcount_hi] = static_cast<uint8_t>((vcount >> 8u) & 0xFFu);
}


uint32_t MemoryBus::OpenBus() const {
    CatchUp();
    if (dma_drives_bus_) {
        return dma_latch_[dma_last_ & 3u];
    }
    return cpu_ != nullptr ? cpu_->PrefetchedOpcode() : 0u;
}


uint16_t MemoryBus::ReadIo16Direct(uint32_t address) const {
    if (address < kIoBase || address + 1u >= kIoBase + kIoSize) {
        return 0u;
    }
    const uint32_t offset = address - kIoBase;
    return static_cast<uint16_t>(io_[offset] | (static_cast<uint16_t>(io_[offset + 1u]) << 8u));
}


uint32_t MemoryBus::ReadIo32Direct(uint32_t address) const {
    if (address < kIoBase || address + 3u >= kIoBase + kIoSize) {
        return 0u;
    }
    const uint32_t offset = address - kIoBase;
    return static_cast<uint32_t>(io_[offset]) |
        (static_cast<uint32_t>(io_[offset + 1u]) << 8u) |
        (static_cast<uint32_t>(io_[offset + 2u]) << 16u) |
        (static_cast<uint32_t>(io_[offset + 3u]) << 24u);
}


void MemoryBus::WriteIo16Direct(uint32_t address, uint16_t value) {
    if (address < kIoBase || address + 1u >= kIoBase + kIoSize) {
        return;
    }
    const uint32_t offset = address - kIoBase;
    io_[offset] = static_cast<uint8_t>(value & 0xFFu);
    io_[offset + 1u] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
}


void MemoryBus::WriteIo32Direct(uint32_t address, uint32_t value) {
    if (address < kIoBase || address + 3u >= kIoBase + kIoSize) {
        return;
    }
    const uint32_t offset = address - kIoBase;
    io_[offset] = static_cast<uint8_t>(value & 0xFFu);
    io_[offset + 1u] = static_cast<uint8_t>((value >> 8u) & 0xFFu);
    io_[offset + 2u] = static_cast<uint8_t>((value >> 16u) & 0xFFu);
    io_[offset + 3u] = static_cast<uint8_t>((value >> 24u) & 0xFFu);
}


bool MemoryBus::DecodeTimerCountAddress(
    uint32_t address,
    uint32_t& timer,
    bool& high_byte) noexcept {
    if (address < kIoBase + 0x100u || address >= kIoBase + 0x110u) {
        return false;
    }

    const uint32_t offset = address - (kIoBase + 0x100u);
    timer = offset / 4u;
    high_byte = (offset & 0x2u) != 0u;
    return true;
}

void MemoryBus::IncrementTimer(uint32_t timer, uint32_t increments) noexcept {
    if (timer >= timer_counters_.size() || increments == 0u ||
        (timer_control_[timer] & 0x0080u) == 0u) {
        return;
    }

    uint32_t remaining = increments;
    while (remaining != 0u) {
        const uint32_t counter = timer_counters_[timer];
        const uint32_t until_overflow = 0x10000u - counter;
        if (remaining < until_overflow) {
            timer_counters_[timer] = static_cast<uint16_t>(counter + remaining);
            return;
        }

        remaining -= until_overflow;
        timer_counters_[timer] = timer_reload_[timer];
        if ((timer_control_[timer] & 0x0040u) != 0u) {
            SetInterruptRequest(static_cast<uint16_t>(1u << (3u + timer)), timers_synced_ + 1u);
        }
        if (timer < 2u) {
            const uint32_t refill = apu_.OnTimerOverflow(timer, ReadIo16Direct(kSoundCntHAddress));
            for (uint32_t fifo = 0u; fifo < 2u; ++fifo) {
                if ((refill & (1u << fifo)) != 0u) {
                    RequestSoundDma(fifo);
                }
            }
        }
        if (timer + 1u < timer_counters_.size() &&
            (timer_control_[timer + 1u] & 0x0084u) == 0x0084u) {
            IncrementTimer(timer + 1u, 1u);
        }
    }
}

void MemoryBus::CatchUp() const {
    if (cpu_ == nullptr) {
        return;
    }
    auto& self = const_cast<MemoryBus&>(*this);
    if (const uint32_t cycles = cpu_->TakeCyclesBeforeAccess()) {
        self.dma_drives_bus_ = false;
        self.Elapse(cycles);
        if (dma_ready_ != 0u && !dma_running_) {
            self.RunDma();
        }
    }
}


void MemoryBus::RunEvents() {
    const uint64_t end = now_;
    while (next_event_ <= end) {
        now_ = next_event_;
        if (now_ >= lcd_event_) {
            core_->OnLcdEvent();
        }
        if (now_ >= timer_event_) {
            SyncTimers(now_);
        }
        if (now_ >= dma_event_) {
            for (uint32_t channel = 0u; channel < dma_due_.size(); ++channel) {
                if (now_ >= dma_due_[channel]) {
                    dma_due_[channel] = kNever;
                    dma_ready_ = static_cast<uint8_t>(dma_ready_ | (1u << channel));
                    attention_ = true;
                }
            }
            RefreshDmaEvent();
        }
        if (now_ >= serial_event_) {
            FinishSerial();
        }
        if (now_ >= multiplayer_event_) {
            StepMultiplayer();
        }
        if (now_ >= interrupt_changes_[0]) {
            std::copy(interrupt_changes_.begin() + 1, interrupt_changes_.end(), interrupt_changes_.begin());
            interrupt_changes_.back() = kNever;
            interrupt_line_ = !interrupt_line_;
            attention_ = true;
        }
        RefreshNextEvent();
    }
    now_ = end;
}


void MemoryBus::RefreshNextEvent() noexcept {
    next_event_ = std::min({lcd_event_, timer_event_, dma_event_, serial_event_, multiplayer_event_, interrupt_changes_[0]});
}


// Every change reaches the CPU, also one that is taken back before the first has arrived (hw-test irq/cancel-irq-*).
void MemoryBus::RefreshInterruptLine(uint64_t time) noexcept {
    const bool requested = PendingInterrupts() != 0u;
    attention_ = true; // a halted CPU wakes up without IME
    if (requested == interrupt_requested_) {
        return;
    }
    interrupt_requested_ = requested;
    const auto free = std::find(interrupt_changes_.begin(), interrupt_changes_.end(), kNever);
    if (free != interrupt_changes_.end()) {
        *free = time + kInterruptDelay;
    } else {
        interrupt_changes_.back() = kNever; // it cannot follow, and these two cancel out
    }
    RefreshNextEvent();
}


void MemoryBus::SyncTimers(uint64_t time) {
    if (time <= timers_synced_) {
        return;
    }
    auto cycles = static_cast<uint32_t>(time - timers_synced_);
    // Stop at every overflow, so that sound samples after it have the new FIFO byte.
    for (uint32_t first = ComputeCyclesUntilTimerOverflow(); cycles > first; first = ComputeCyclesUntilTimerOverflow()) {
        StepTimers(first);
        cycles -= first;
    }
    StepTimers(cycles);
    RefreshTimerEvent();
}

// `cycles` do not go past an overflow, so the FIFO output levels are constant across them.
void MemoryBus::StepTimers(uint32_t cycles) {
    apu_.Advance(cycles, ReadIo16Direct(kSoundCntLAddress), ReadIo16Direct(kSoundCntHAddress),
        ReadIo16Direct(kSoundCntXAddress), Io16(kSoundBiasAddress));
    const uint64_t from = timers_synced_;
    timers_synced_ += cycles;
    for (uint32_t timer = 0u; timer < timer_counters_.size(); ++timer) {
        const uint16_t control = timer_control_[timer];
        if (!CountsCycles(timer, control)) {
            continue;
        }

        // One divider serves all timers and never restarts.
        const uint32_t shift = kPrescalerShifts[control & 0x3u];
        IncrementTimer(timer, static_cast<uint32_t>((timers_synced_ >> shift) - (from >> shift)));
    }
}

// Cascaded timers only tick when a lower timer overflows, so the earliest
// prescaled overflow bounds every timer event, IRQ or not.
uint32_t MemoryBus::ComputeCyclesUntilTimerOverflow() const noexcept {
    uint32_t earliest = std::numeric_limits<uint32_t>::max();
    for (uint32_t timer = 0u; timer < timer_counters_.size(); ++timer) {
        const uint16_t control = timer_control_[timer];
        if (!CountsCycles(timer, control)) {
            continue;
        }
        const uint32_t shift = kPrescalerShifts[control & 0x3u];
        const uint32_t ticks = 0x10000u - timer_counters_[timer];
        const uint32_t cycles = (ticks << shift) - static_cast<uint32_t>(timers_synced_ & ((1u << shift) - 1u));
        earliest = std::min(earliest, cycles);
    }
    return earliest;
}

void MemoryBus::RefreshTimerEvent() noexcept {
    const uint32_t cycles = ComputeCyclesUntilTimerOverflow();
    timer_event_ = cycles == std::numeric_limits<uint32_t>::max() ? kNever : timers_synced_ + cycles;
    RefreshNextEvent();
}


void MemoryBus::SetInterruptRequest(uint16_t flags, uint64_t time) noexcept {
    const uint16_t current = ReadIo16Direct(kInterruptFlagAddress);
    WriteIo16Direct(kInterruptFlagAddress, static_cast<uint16_t>(current | flags));
    RefreshInterruptLine(time);
}

uint8_t MemoryBus::Read8(uint32_t address) const {
    if ((address >> 28u) == 0u) {
        if (const uint8_t* page = read_pages_[address >> arm::FastMemory::kPageShift]) {
            if ((gpio_control_ & 1u) == 0u || static_cast<uint32_t>(address - 0x080000C0u) >= 0x10u) {
                return page[address & arm::FastMemory::kPageMask];
            }
        }
    }
    return Read8Slow(address);
}


uint8_t MemoryBus::Read8Slow(uint32_t address) const {
    switch (address >> 24u) {
    case 0x00u:
        if (address < kBiosSize) {
            if (!cpu_in_bios_) {
                return static_cast<uint8_t>((bios_latch_ >> ((address & 3u) * 8u)) & 0xFFu);
            }
            return bios_[address];
        }
        return static_cast<uint8_t>(OpenBus() >> ((address & 3u) * 8u));
    case 0x02u:
        return ReadFromMirroredSpan(ewram_, kEwramBase, address);
    case 0x03u:
        return ReadFromMirroredSpan(iwram_, kIwramBase, address);
    case 0x04u: {
        const uint32_t offset = address - kIoBase;
        const uint32_t word = (offset >> 2u) * 2u;
        if (offset >= kIoSize || (kIoReadMask[word] | kIoReadMask[word + 1u]) == 0u) {
            return static_cast<uint8_t>(OpenBus() >> ((address & 3u) * 8u)); // nothing readable in the whole word
        }
        const uint8_t read_mask = static_cast<uint8_t>(kIoReadMask[offset >> 1u] >> ((offset & 1u) * 8u));
        if (offset >= 0x100u && offset < 0x110u) {
            CatchUp();
            SyncTimers();
            const uint32_t timer = (offset - 0x100u) >> 2u;
            const uint32_t byte_in_register = offset & 0x3u;
            if (byte_in_register < 2u) {
                return static_cast<uint8_t>((timer_counters_[timer] >> (byte_in_register * 8u)) & 0xFFu);
            }
            return byte_in_register == 2u
                ? static_cast<uint8_t>(timer_control_[timer] & 0x00FFu)
                : 0u;
        }
        if (offset == 0x130u) {
            return static_cast<uint8_t>(keyinput_state_ & 0xFFu);
        }
        if (offset == 0x131u) {
            return static_cast<uint8_t>((keyinput_state_ >> 8u) & 0xFFu);
        }
        if (InSerial(address)) {
            CatchUp();
            if (address == 0x0400012Bu && (Io16(kSioCntAddress) & 0x3000u) == 0x3000u) return 0u;
            return static_cast<uint8_t>(ReadSerial(address & ~1u) >> ((address & 1u) * 8u));
        }
        if (offset == 0x300u) {
            return postflg_;
        }
        if (offset == 0x301u) {
            return 0u;
        }
        if (offset == 0x204u) {
            return static_cast<uint8_t>(waitcnt_ & 0xFFu);
        }
        if (offset == 0x205u) {
            return static_cast<uint8_t>((waitcnt_ >> 8u) & 0xFFu);
        }
        if (address >= kPsgFirstAddress && address <= kPsgLastAddress) {
            return static_cast<uint8_t>(io_[offset] & kPsgReadMask[address - kPsgFirstAddress]);
        }
        if (address == kSoundCntXAddress) {
            CatchUp();
            SyncTimers();
            return static_cast<uint8_t>((io_[offset] & 0x80u) | apu_.active_channels());
        }
        if (address >= kWaveRamAddress && address < kWaveRamAddress + 16u) {
            CatchUp();
            SyncTimers();
            return apu_.ReadWave(address - kWaveRamAddress);
        }
        CatchUp();
        return static_cast<uint8_t>(io_[offset] & read_mask);
    }
    case 0x05u:
        WaitForVideo(address, 1u);
        return palette_[address & (kPaletteSize - 1u)];
    case 0x06u:
        WaitForVideo(address, 1u);
        return VramAnswers(address) ? vram_[NormalizeVramOffset(address)] : uint8_t{0u};
    case 0x07u:
        WaitForVideo(address, 1u);
        return oam_[address & (kOamSize - 1u)];
    case 0x08u: case 0x09u: case 0x0Au: case 0x0Bu: case 0x0Cu: case 0x0Du:
        if (InEepromWindow(address)) {
            return static_cast<uint8_t>(backup_.ReadEepromBit());
        }
        if (InGpio(address) && (gpio_control_ & 1u) != 0u) {
            return ReadGpio(address);
        }
        return ReadRom(address);
    case 0x0Eu:
    case 0x0Fu:
        if (HasTiltSensor() && TiltSensor::Owns(address - kSaveBase)) {
            return tilt_.Read(address - kSaveBase);
        }
        return backup_.Read8(address - kSaveBase);
    default:
        return static_cast<uint8_t>(OpenBus() >> ((address & 3u) * 8u));
    }
}


// GBATEK "GBA Cart Protections": Classic NES Series carts (game code F...) mirror their ROM through the window.
bool MemoryBus::RomMirrors() const noexcept {
    return rom_.size() > 0xACu && rom_[0xACu] == 'F';
}


// GBATEK "GBA Unpredictable Things": with no ROM behind the address, the bus still holds the halfword address.
uint8_t MemoryBus::ReadRom(uint32_t address) const noexcept {
    const uint32_t offset = address & 0x01FFFFFFu;
    if (offset < rom_.size()) {
        return rom_[offset];
    }
    if (RomMirrors()) {
        return rom_[offset % rom_.size()];
    }
    return static_cast<uint8_t>((address >> 1u) >> ((address & 1u) * 8u));
}


void MemoryBus::RefreshFastPages() noexcept {
    constexpr uint32_t kShift = arm::FastMemory::kPageShift;
    constexpr uint32_t kSize = arm::FastMemory::kPageSize;
    constexpr uint32_t kMask = arm::FastMemory::kPageMask;

    std::fill(read_pages_.begin(), read_pages_.end(), nullptr);
    std::fill(write_pages_.begin(), write_pages_.end(), nullptr);

    if (ewram_.size() == kEwramSize) {
        for (uint32_t p = 0x02000000u >> kShift; p < (0x03000000u >> kShift); ++p) {
            uint8_t* ptr = ewram_.data() + ((p & 15u) << kShift);
            read_pages_[p] = ptr;
            write_pages_[p] = ptr;
        }
    }
    if (iwram_.size() == kIwramSize) {
        for (uint32_t p = 0x03000000u >> kShift; p < (0x04000000u >> kShift); ++p) {
            uint8_t* ptr = iwram_.data() + ((p & 1u) << kShift);
            read_pages_[p] = ptr;
            write_pages_[p] = ptr;
        }
    }
    if (!rom_.empty()) {
        const size_t rom_size = rom_.size();
        const bool mirrored_pages = (rom_size & kMask) == 0u && RomMirrors();
        for (uint32_t p = 0x08000000u >> kShift; p < (0x0E000000u >> kShift); ++p) {
            const uint32_t offset = (p & 2047u) << kShift;
            if (offset + kSize <= rom_size) {
                read_pages_[p] = rom_.data() + offset;
            } else if (mirrored_pages) {
                read_pages_[p] = rom_.data() + (offset % rom_size);
            } // else ReadRom fills in the open bus past the end
        }
        if (backup_.type() == BackupType::Eeprom) {
            if (rom_size <= 0x01000000u) {
                for (uint32_t p = 0x0D000000u >> kShift; p < (0x0E000000u >> kShift); ++p) {
                    read_pages_[p] = nullptr;
                }
            } else {
                read_pages_[0x0DFFFF00u >> kShift] = nullptr;
            }
        }
    }
    RefreshGpioPage();
}


void MemoryBus::RefreshGpioPage() noexcept {
    constexpr uint32_t kShift = arm::FastMemory::kPageShift;
    constexpr uint32_t kSize = arm::FastMemory::kPageSize;
    constexpr uint32_t kGpioPage = 0x08000000u >> kShift;
    read_pages_[kGpioPage] = (rom_.size() >= kSize) ? rom_.data() : nullptr;
    fast_memory_.read_hole_start = 0x080000C0u;
    fast_memory_.read_hole_size = (gpio_control_ & 1u) != 0u ? 0x10u : 0u;
    ++fast_memory_.revision;
}


// GBATEK "GBA Cart I/O Port (GPIO)": input bits of the data register come from the devices (the RTC drives SIO, the
// solar sensor its flag, the gyro its data).
uint8_t MemoryBus::ReadGpio(uint32_t address) const noexcept {
    if ((address & 1u) != 0u) {
        return 0u; // bits 4-15 read as zero
    }
    switch (address - 0x080000C4u) {
    case 0u: {
        const uint32_t input = HasGyroSensor() ? (gyro_.data() ? GyroSensor::kData : 0u)
            : (rtc_.sio() ? CartRtc::kSio : 0u) | (HasSolarSensor() && solar_.flag() ? SolarSensor::kFlag : 0u);
        return static_cast<uint8_t>(((gpio_data_ & gpio_direction_) | (input & ~gpio_direction_)) & 0x0Fu);
    }
    case 2u: return gpio_direction_;
    default: return gpio_control_;
    }
}


void MemoryBus::WriteGpio(uint32_t address, uint16_t value) noexcept {
    switch (address - 0x080000C4u) {
    case 0u: gpio_data_ = static_cast<uint8_t>(value & 0x0Fu); break;
    case 2u: gpio_direction_ = static_cast<uint8_t>(value & 0x0Fu); break;
    default:
        gpio_control_ = static_cast<uint8_t>(value & 1u);
        RefreshGpioPage();
        return;
    }
    const uint8_t pins = static_cast<uint8_t>(gpio_data_ & gpio_direction_); // only driven lines reach the chips
    if (!HasSolarSensor() && (pins & 8u) != 0u) rumble_latched_ = true;
    rtc_.WritePins(pins); // ignores them while its CS is low
    solar_.WritePins(pins);
    gyro_.WritePins(pins);
}


MemoryBus::MemoryBus()
    : read_pages_(arm::FastMemory::kPageCount, nullptr),
      write_pages_(arm::FastMemory::kPageCount, nullptr) {
    fast_memory_.read_pages = read_pages_.data();
    fast_memory_.write_pages = write_pages_.data();
    bios_ = HleBiosImage();
    RefreshFastPages();
    RefreshAccessTimes();
}


void MemoryBus::RefreshAccessTimes() noexcept {
    for (uint32_t region = 0u; region < 16u; ++region) {
        for (int code = 0; code < 2; ++code) {
            for (int sequential = 0; sequential < 2; ++sequential) {
                for (int wide = 0; wide < 2; ++wide) {
                    access_times_.cost[region][code][sequential][wide] = static_cast<uint8_t>(
                        AccessCycles(region << 24u, wide != 0 ? 4u : 2u, sequential != 0, code != 0));
                }
            }
        }
    }
    access_times_.cartridge_prefetch = (waitcnt_ & 0x4000u) != 0u;
    ++fast_memory_.revision;
}


uint32_t MemoryBus::AccessCycles(uint32_t address, uint32_t width, bool sequential, bool /*code*/) const {
    // WAITCNT first-access (N) waitstates 0-3 -> 4,3,2,8; second-access (S) per waitstate area.
    static constexpr std::array<uint32_t, 4u> kFirstWait = {4u, 3u, 2u, 8u};
    static constexpr std::array<uint32_t, 3u> kSecondWait = {2u, 4u, 8u};
    switch (address >> 24u) {
    case 0x02u: // EWRAM: 16-bit bus, 2 waitstates
        return width == 4u ? 6u : 3u;
    case 0x05u: // palette and VRAM: 16-bit bus
    case 0x06u:
        return width == 4u ? 2u : 1u;
    case 0x08u: case 0x09u: case 0x0Au: case 0x0Bu: case 0x0Cu: case 0x0Du: {
        const uint32_t area = ((address >> 24u) - 0x08u) / 2u; // WS0, WS1, WS2
        const uint32_t first = kFirstWait[(waitcnt_ >> (2u + area * 3u)) & 3u];
        const uint32_t second = (waitcnt_ & (1u << (4u + area * 3u))) != 0u ? 1u : kSecondWait[area];
        const uint32_t cycles = 1u + (sequential ? second : first);
        return width == 4u ? cycles + 1u + second : cycles; // 32-bit: two halfwords on the 16-bit bus
    }
    case 0x0Eu: // SRAM/FLASH: 8-bit bus
    case 0x0Fu:
        return 1u + kFirstWait[waitcnt_ & 3u];
    default: // BIOS, IWRAM, I/O, OAM: 32-bit, no waitstates
        return 1u;
    }
}


uint16_t MemoryBus::Read16(uint32_t address) const {
    if ((address >> 28u) == 0u && (address & 1u) == 0u) {
        if (const uint8_t* page = read_pages_[address >> arm::FastMemory::kPageShift]) {
            if ((gpio_control_ & 1u) == 0u || static_cast<uint32_t>(address - 0x080000C0u) >= 0x10u) {
                uint16_t value;
                std::memcpy(&value, page + (address & arm::FastMemory::kPageMask), sizeof(value));
                return value;
            }
        }
        const uint32_t region = address >> 24u;
        if (region == 0x05u) {
            WaitForVideo(address, 2u);
            uint16_t value;
            std::memcpy(&value, palette_.data() + (address & (kPaletteSize - 1u)), sizeof(value));
            return value;
        }
        if (region == 0x06u) {
            WaitForVideo(address, 2u);
            uint16_t value = 0u;
            if (VramAnswers(address)) {
                std::memcpy(&value, vram_.data() + NormalizeVramOffset(address), sizeof(value));
            }
            return value;
        }
        if (region == 0x07u) {
            WaitForVideo(address, 2u);
            uint16_t value;
            std::memcpy(&value, oam_.data() + (address & (kOamSize - 1u)), sizeof(value));
            return value;
        }
    }
    return Read16Slow(address);
}


uint16_t MemoryBus::Read16Slow(uint32_t address) const {
    if ((address & ~1u) == kSioCntAddress || (address & ~1u) == 0x0400012Au) {
        CatchUp();
        return ReadSerial(address & ~1u); // one hardware access: UART FIFO reads must not consume a byte per lane
    }
    if ((address & 1u) == 0u) {
        if (address < kBiosSize) {
            if (!cpu_in_bios_) {
                return static_cast<uint16_t>(bios_latch_ >> ((address & 2u) * 8u));
            }
            uint16_t value;
            std::memcpy(&value, &bios_[address], sizeof(value));
            return value;
        }
        const uint32_t io_offset = address - kIoBase;
        if (io_offset < 0x60u && kIoReadMask[io_offset >> 1u] != 0u) {
            CatchUp();
            return static_cast<uint16_t>(Io16(address) & kIoReadMask[io_offset >> 1u]);
        }
    }
    if (InEepromWindow(address)) {
        return backup_.ReadEepromBit(); // one serial bit per halfword
    }
    if (address >= kSaveBase && address < kSaveEnd) {
        return static_cast<uint16_t>(Read8(address) * 0x0101u); // 8-bit bus: the byte appears in both halves
    }
    const uint16_t lo = Read8(address);
    const uint16_t hi = Read8(address + 1);
    return static_cast<uint16_t>(lo | (hi << 8));
}


uint32_t MemoryBus::Read32(uint32_t address) const {
    if ((address >> 28u) == 0u && (address & 3u) == 0u) {
        if (const uint8_t* page = read_pages_[address >> arm::FastMemory::kPageShift]) {
            if ((gpio_control_ & 1u) == 0u || static_cast<uint32_t>(address - 0x080000C0u) >= 0x10u) {
                uint32_t value;
                std::memcpy(&value, page + (address & arm::FastMemory::kPageMask), sizeof(value));
                return value;
            }
        }
        const uint32_t region = address >> 24u;
        if (region == 0x05u) {
            WaitForVideo(address, 4u);
            uint32_t value;
            std::memcpy(&value, palette_.data() + (address & (kPaletteSize - 1u)), sizeof(value));
            return value;
        }
        if (region == 0x06u) {
            WaitForVideo(address, 4u);
            uint32_t value = 0u;
            if (VramAnswers(address)) {
                std::memcpy(&value, vram_.data() + NormalizeVramOffset(address), sizeof(value));
            }
            return value;
        }
        if (region == 0x07u) {
            WaitForVideo(address, 4u);
            uint32_t value;
            std::memcpy(&value, oam_.data() + (address & (kOamSize - 1u)), sizeof(value));
            return value;
        }
    }
    return Read32Slow(address);
}


uint32_t MemoryBus::Read32Slow(uint32_t address) const {
    if ((address & ~3u) == kSioCntAddress) {
        CatchUp();
        address &= ~3u;
        const uint32_t low = ReadSerial(address);
        return low | (uint32_t{ReadSerial(address + 2u)} << 16u);
    }
    if ((address & 3u) == 0u && address < kBiosSize) {
        if (!cpu_in_bios_) {
            return bios_latch_;
        }
        uint32_t value;
        std::memcpy(&value, &bios_[address], sizeof(value));
        return value;
    }
    if (InEepromWindow(address)) {
        return backup_.ReadEepromBit();
    }
    if (address >= kSaveBase && address < kSaveEnd) {
        return Read8(address) * 0x01010101u;
    }
    const uint32_t b0 = Read8(address);
    const uint32_t b1 = Read8(address + 1);
    const uint32_t b2 = Read8(address + 2);
    const uint32_t b3 = Read8(address + 3);
    return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
}


void MemoryBus::Write8(uint32_t address, uint8_t value) {
    if ((address >> 28u) == 0u) {
        if (uint8_t* page = write_pages_[address >> arm::FastMemory::kPageShift]) {
            page[address & arm::FastMemory::kPageMask] = value;
            return;
        }
    }
    if (address >= kEwramBase && address < kEwramBase + 0x01000000u) {
        WriteToMirroredSpan(ewram_, kEwramBase, address, value);
        return;
    }
    if (address >= kIwramBase && address < kIwramBase + 0x01000000u) {
        WriteToMirroredSpan(iwram_, kIwramBase, address, value);
        return;
    }
    if (address >= kIoBase && address < kIoBase + kIoSize) {
        CatchUp();
        if (address >= kPsgFirstAddress && address < kFifoBAddress + 4u) {
            SyncTimers();
        }
        uint32_t timer = 0u;
        bool high_byte = false;
        if (DecodeTimerCountAddress(address, timer, high_byte)) {
            const uint32_t byte_in_register = (address - (kIoBase + 0x100u)) & 0x3u;
            const uint32_t timer_base = kIoBase + 0x100u + (timer * 4u);
            SyncTimers(now_ + kTimerWriteDelay);
            if (!high_byte) {
                io_[address - kIoBase] = value;
                timer_reload_[timer] = ReadIo16Direct(timer_base);
            } else if (byte_in_register == 2u) {
                if ((timer_control_[timer] & 0x0080u) == 0u && (value & 0x0080u) != 0u) {
                    SyncTimers(now_ + kTimerStartDelay);
                    timer_counters_[timer] = timer_reload_[timer];
                }
                io_[address - kIoBase] = value;
                timer_control_[timer] = value;
                RefreshTimerEvent();
            }
            return;
        }
        if (address == kKeyInputAddress || address == kKeyInputAddress + 1u || address == kVCountAddress ||
            address == kVCountAddress + 1u) {
            return;
        }
        if ((address & ~1u) == kKeyCntAddress) {
            const uint32_t shift = (address & 1u) * 8u;
            WriteKeyCnt(static_cast<uint16_t>((Io16(kKeyCntAddress) & ~(0xFFu << shift)) | (static_cast<uint32_t>(value) << shift)));
            return;
        }
        if (InSerial(address)) {
            if (address == 0x0400012Bu && (Io16(kSioCntAddress) & 0x3000u) == 0x3000u) return;
            const uint32_t shift = (address & 1u) * 8u;
            WriteSerial(address & ~1u, static_cast<uint16_t>((Io16(address) & ~(0xFFu << shift)) | (static_cast<uint32_t>(value) << shift)));
            return;
        }
        if (address == kPostFlgAddress + 1u) {
            // HALTCNT is write-only, and out of reach for code outside the BIOS. Bit 7 distinguishes STOP from HALT.
            if (cpu_in_bios_) {
                RequestHalt((value & 0x80u) != 0u);
            }
            return;
        }
        if (address == kInterruptFlagAddress || address == kInterruptFlagAddress + 1u) {
            const uint16_t current_if = ReadIo16Direct(kInterruptFlagAddress);
            const uint16_t clear_mask = (address == kInterruptFlagAddress)
                ? static_cast<uint16_t>(value)
                : static_cast<uint16_t>(static_cast<uint16_t>(value) << 8u);
            WriteIo16Direct(kInterruptFlagAddress, static_cast<uint16_t>(current_if & ~clear_mask));
            RefreshInterruptLine(now_ + 1u);
            return;
        }

        if (address == kPostFlgAddress) {
            if (cpu_in_bios_) {
                postflg_ = static_cast<uint8_t>(postflg_ | (value & 1u)); // once set, it stays
            }
            return;
        }
        if (address == kWaitCntAddress || address == kWaitCntAddress + 1u) {
            if (address == kWaitCntAddress) {
                waitcnt_ = static_cast<uint16_t>((waitcnt_ & 0xFF00u) | value);
            } else {
                waitcnt_ = static_cast<uint16_t>((waitcnt_ & 0x00FFu) | (static_cast<uint16_t>(value) << 8u));
            }
            RefreshAccessTimes();
            io_[address - kIoBase] = value;
            return;
        }

        if (address >= kFifoAAddress && address < kFifoBAddress + 4u) {
            apu_.WriteFifo((address - kFifoAAddress) / 4u, value);
            return;
        }
        if (address >= kPsgFirstAddress && address <= kPsgLastAddress) {
            if ((io_[kSoundCntXAddress - kIoBase] & 0x80u) == 0u) {
                return; // the PSG registers stay zero while sound is off (SOUNDCNT_X bit 7)
            }
            io_[address - kIoBase] = value;
            apu_.WritePsg(address, value);
            return;
        }
        if (address >= kWaveRamAddress && address < kWaveRamAddress + 16u) {
            apu_.WriteWave(address - kWaveRamAddress, value);
            return;
        }
        if (address == kSoundCntXAddress) {
            const bool was_on = (io_[address - kIoBase] & 0x80u) != 0u;
            io_[address - kIoBase] = static_cast<uint8_t>(value & 0x80u); // bits 0-3 are read-only status
            if (was_on && (value & 0x80u) == 0u) {
                std::fill(io_.begin() + (kPsgFirstAddress - kIoBase), io_.begin() + (kPsgLastAddress + 1u - kIoBase), 0u);
                apu_.PowerOffPsg();
            }
            return;
        }
        if (address == kSoundCntHAddress + 1u) {
            // Bits 11 and 15 reset FIFO A/B and are not stored.
            if ((value & 0x08u) != 0u) {
                apu_.ResetFifo(0u);
            }
            if ((value & 0x80u) != 0u) {
                apu_.ResetFifo(1u);
            }
            value = static_cast<uint8_t>(value & ~0x88u);
        }
        if (address == kDispStatAddress) {
            // DISPSTAT bits 0-2 are LCD status flags owned by the video timing, not the CPU.
            const uint8_t status_mask = kDispStatVBlank | kDispStatHBlank | kDispStatVCounter;
            value = static_cast<uint8_t>((value & ~status_mask) | (io_[address - kIoBase] & status_mask));
        }
        const bool affine_reference = address - kBg2AffineAddress < 0x20u && (address & 8u) != 0u;
        if (core_ != nullptr && address - kIoBase < 0x58u && (address & ~3u) != kDispStatAddress &&
            (value != io_[address - kIoBase] || affine_reference)) {
            core_->DrawSoFar();
        }
        if (affine_reference) {
            const uint32_t register_index = ((address >> 3u) & 2u) | ((address >> 2u) & 1u); // BG2X, BG2Y, BG3X, BG3Y
            affine_written_ = static_cast<uint8_t>(affine_written_ | (1u << register_index));
        }
        const uint8_t previous = io_[address - kIoBase];
        io_[address - kIoBase] = value;
        if (address == kDispCntAddress || address == kDispCntAddress + 1u) {
            ++dispcnt_write_count_;
            last_dispcnt_written_ = ReadIo16Direct(kDispCntAddress);
        }
        if (address == kDispStatAddress + 1u && core_ != nullptr) {
            core_->CompareVCount();
        } else if (address - kInterruptEnableAddress < 2u || address == kInterruptMasterEnableAddress) {
            RefreshInterruptLine(now_ + 1u);
        }
        for (uint32_t channel = 0u; channel < kDmaControlHighByteAddresses.size(); ++channel) {
            if (address == kDmaControlHighByteAddresses[channel]) {
                OnDmaControlWrite(channel, previous);
            }
        }
        return;
    }
    if (address >= kPaletteBase && address < kPaletteBase + 0x01000000u) {
        WaitForVideo(address, 1u);
        palette_written_ = true;
        const size_t offset = static_cast<size_t>((address - kPaletteBase) & (palette_.size() - 1u)) & ~size_t{1u};
        palette_[offset] = value;
        palette_[offset + 1u] = value;
        return;
    }
    if (address >= kVramBase && address < kVramBase + 0x01000000u) {
        const uint32_t offset = NormalizeVramOffset(address);
        const uint32_t mode = ReadIo16Direct(kDispCntAddress) & kModeMask;
        const uint32_t object_tile_boundary = mode >= 3u ? 0x00014000u : 0x00010000u;
        if (offset >= object_tile_boundary || !VramAnswers(address)) {
            return; // Byte writes to OBJ tile memory are ignored.
        }
        WaitForVideo(address, 1u);
        const uint32_t aligned_address = address & ~1u;
        vram_[NormalizeVramOffset(aligned_address)] = value;
        vram_[NormalizeVramOffset(aligned_address + 1u)] = value;
        return;
    }
    if (address >= kOamBase && address < kOamBase + 0x01000000u) {
        return; // OAM accepts only halfword and word writes.
    }
    if (address >= kSaveBase && address < kSaveEnd) {
        if (HasTiltSensor() && TiltSensor::Owns(address - kSaveBase)) {
            tilt_.Write(address - kSaveBase, value);
        } else {
            backup_.Write8(address - kSaveBase, value);
        }
        return;
    }
}


void MemoryBus::Write16(uint32_t address, uint16_t value) {
    address &= ~1u;
    if ((address >> 28u) == 0u) {
        if (uint8_t* page = write_pages_[address >> arm::FastMemory::kPageShift]) {
            std::memcpy(page + (address & arm::FastMemory::kPageMask), &value, sizeof(value));
            return;
        }
        const uint32_t region = address >> 24u;
        if (region == 0x05u) {
            WaitForVideo(address, 2u);
            palette_written_ = true;
            std::memcpy(&palette_[address & (kPaletteSize - 1u)], &value, sizeof(value));
            return;
        }
        if (region == 0x06u) {
            WaitForVideo(address, 2u);
            if (VramAnswers(address)) {
                std::memcpy(&vram_[NormalizeVramOffset(address)], &value, sizeof(value));
            }
            return;
        }
        if (region == 0x07u) {
            WaitForVideo(address, 2u);
            oam_written_ = true;
            object_schedule_.line = 0xFFFFFFFFu;
            std::memcpy(&oam_[address & (kOamSize - 1u)], &value, sizeof(value));
            return;
        }
    }
    if (InEepromWindow(address)) {
        backup_.WriteEepromBit(value);
        return;
    }
    if (InGpio(address)) {
        WriteGpio(address, value); // the port takes 16/32-bit stores only (GBATEK)
        return;
    }
    if (address >= kSaveBase && address < kSaveEnd) {
        Write8(address, static_cast<uint8_t>(value)); // 8-bit bus: one byte reaches the chip
        return;
    }
    if (address == kKeyCntAddress) {
        WriteKeyCnt(value); // both bytes at once: half a new combination must not raise the IRQ
        return;
    }
    if (InSerial(address)) {
        CatchUp();
        WriteSerial(address, value); // the same for its start bit and mode
        return;
    }
    Write8(address, static_cast<uint8_t>(value & 0xFFu));
    Write8(address + 1u, static_cast<uint8_t>(value >> 8u));
}


void MemoryBus::Write32(uint32_t address, uint32_t value) {
    address &= ~3u;
    if ((address >> 28u) == 0u) {
        if (uint8_t* page = write_pages_[address >> arm::FastMemory::kPageShift]) {
            std::memcpy(page + (address & arm::FastMemory::kPageMask), &value, sizeof(value));
            return;
        }
        const uint32_t region = address >> 24u;
        if (region == 0x05u) {
            WaitForVideo(address, 4u);
            palette_written_ = true;
            std::memcpy(&palette_[address & (kPaletteSize - 1u)], &value, sizeof(value));
            return;
        }
        if (region == 0x06u) {
            WaitForVideo(address, 4u);
            if (VramAnswers(address)) {
                std::memcpy(&vram_[NormalizeVramOffset(address)], &value, sizeof(value));
            }
            return;
        }
        if (region == 0x07u) {
            WaitForVideo(address, 4u);
            oam_written_ = true;
            object_schedule_.line = 0xFFFFFFFFu;
            std::memcpy(&oam_[address & (kOamSize - 1u)], &value, sizeof(value));
            return;
        }
    }
    if (address >= kSaveBase && address < kSaveEnd) {
        Write8(address, static_cast<uint8_t>(value));
        return;
    }
    Write16(address, static_cast<uint16_t>(value & 0xFFFFu));
    Write16(address + 2u, static_cast<uint16_t>(value >> 16u));
}


uint16_t MemoryBus::Read16Unaligned(uint32_t address) const {
    if (address >= kSaveBase && address < kSaveEnd) {
        return static_cast<uint16_t>(Read8(address) * 0x0101u);
    }
    return Read16(address & ~1u);
}


uint32_t MemoryBus::Read32Unaligned(uint32_t address) const {
    if (address >= kSaveBase && address < kSaveEnd) {
        return Read8(address) * 0x01010101u;
    }
    return Read32(address & ~3u);
}


void MemoryBus::Write16Unaligned(uint32_t address, uint16_t value) {
    if (address >= kSaveBase && address < kSaveEnd) {
        Write8(address, static_cast<uint8_t>((value >> ((address & 1u) * 8u)) & 0xFFu));
        return;
    }
    Write16(address & ~1u, value);
}


void MemoryBus::Write32Unaligned(uint32_t address, uint32_t value) {
    if (address >= kSaveBase && address < kSaveEnd) {
        Write8(address, static_cast<uint8_t>((value >> ((address & 3u) * 8u)) & 0xFFu));
        return;
    }
    Write32(address & ~3u, value);
}


uint16_t MemoryBus::Fetch16(uint32_t address) const {
    if (address < kBiosSize) {
        const uint32_t aligned = address & ~3u;
        bios_latch_ = static_cast<uint32_t>(bios_[aligned]) |
            (static_cast<uint32_t>(bios_[aligned + 1u]) << 8u) |
            (static_cast<uint32_t>(bios_[aligned + 2u]) << 16u) |
            (static_cast<uint32_t>(bios_[aligned + 3u]) << 24u);
        return static_cast<uint16_t>(bios_[address & ~1u] | (static_cast<uint16_t>(bios_[(address & ~1u) + 1u]) << 8u));
    }
    return Read16(address);
}


uint32_t MemoryBus::Fetch32(uint32_t address) const {
    if (address < kBiosSize) {
        const uint32_t aligned = address & ~3u;
        bios_latch_ = static_cast<uint32_t>(bios_[aligned]) |
            (static_cast<uint32_t>(bios_[aligned + 1u]) << 8u) |
            (static_cast<uint32_t>(bios_[aligned + 2u]) << 16u) |
            (static_cast<uint32_t>(bios_[aligned + 3u]) << 24u);
        return bios_latch_;
    }
    return Read32(address);
}



bool MemoryBus::RanBuiltInBios(uint32_t pc) const {
    const std::vector<uint8_t> built_in = HleBiosImage();
    const auto fetched = [&](const std::vector<uint8_t>& image, uint32_t address) {
        return address < image.size() && std::memcmp(&image[address], &bios_latch_, sizeof(bios_latch_)) == 0;
    };
    for (uint32_t address = pc & ~3u; address <= pc + 8u; address += 4u) { // up to two opcodes ahead
        if (bios_latch_ != 0u && fetched(built_in, address) && !fetched(bios_file_, address)) {
            return true;
        }
    }
    return false;
}


// Before version 13 every timer had a prescaler of its own. Now they share one divider, which goes on from the slowest one.
void MemoryBus::SyncOlderClock(core::StateStream& s) {
    std::array<uint32_t, 4u> phases{};
    s.Value(phases);
    now_ = 0u;
    uint32_t slowest = 0u;
    for (size_t timer = 0u; timer < phases.size(); ++timer) {
        const uint32_t shift = kPrescalerShifts[timer_control_[timer] & 3u];
        if (CountsCycles(static_cast<uint32_t>(timer), timer_control_[timer]) && shift > slowest) {
            slowest = shift;
            now_ = phases[timer] & ((1u << shift) - 1u);
        }
    }
    timers_synced_ = now_;
}


void MemoryBus::SyncState(core::StateStream& s, bool in_bios_call) {
    SyncTimers();
    const bool older = s.version() < 13u; // only when loading; their clock was a row of counters
    s.Tag("GBMB");
    s.Identity(rom_);
    s.Buffer(ewram_);
    s.Buffer(iwram_);
    s.Value(palette_);
    s.Value(vram_);
    s.Value(oam_);
    s.Value(io_);
    s.Value(gpio_data_);
    s.Value(gpio_direction_);
    s.Value(gpio_control_);
    s.Value(keyinput_state_);
    s.Value(postflg_);
    s.Value(waitcnt_);
    s.Value(halt_requested_);
    if (older) {
        s.Skip(1u);
    }
    s.Value(timer_reload_);
    s.Value(timer_counters_);
    s.Value(timer_control_);
    if (older) {
        SyncOlderClock(s);
    } else {
        s.Value(now_);
        s.Value(timers_synced_);
        s.Require(now_ < kNever / 2u && timers_synced_ - now_ <= kTimerStartDelay);
    }
    s.Value(dma_source_);
    s.Value(dma_destination_);
    s.Value(dma_count_);
    s.Value(cpu_in_bios_);
    s.Value(bios_latch_);
    if (s.version() >= 7u) {
        s.Value(affine_written_);
    } else {
        affine_written_ = 0u;
    }
    if (older) {
        uint32_t wait = 0u; // for a DMA that has moved its data already
        if (s.version() >= 7u) {
            s.Value(wait);
        }
        if (cpu_ != nullptr && s.ok()) {
            cpu_->Stall(wait);
        }
    }
    if (s.version() >= 8u) {
        s.Value(stop_requested_);
    } else {
        stop_requested_ = false;
    }
    if (!older) {
        s.Value(dma_remaining_);
        s.Value(dma_latch_);
        s.Value(dma_due_);
        s.Value(dma_ready_);
        s.Value(dma_timed_);
        s.Value(dma_last_);
        s.Value(dma_rom_address_);
        s.Value(dma_running_);
        s.Value(video_capture_);
        s.Value(dma_drives_bus_);
        s.Require(dma_ready_ < 16u && dma_last_ <= kNoChannel);
        s.Value(interrupt_changes_);
        s.Value(interrupt_requested_);
        s.Value(interrupt_line_);
    } else {
        dma_remaining_ = {};
        dma_latch_ = {};
        dma_due_.fill(kNever);
        dma_ready_ = 0u;
        dma_running_ = false;
        dma_drives_bus_ = false;
        StartVideoCapture();
        interrupt_changes_.fill(kNever);
        interrupt_line_ = interrupt_requested_ = PendingInterrupts() != 0u;
    }
    SyncSerial(s);
    apu_.SyncState(s);
    rtc_.SyncState(s);
    backup_.SyncState(s);
    if (s.version() >= 10u) {
        solar_.SyncState(s);
        if (older) {
            s.Skip(1u);
        }
    } else { // none of the older versions had them
        solar_.WritePins(SolarSensor::kReset);
    }
    if (!older) {
        gyro_.SyncState(s);
        tilt_.SyncState(s);
    }
    if (s.version() >= 11u) {
        bool from_file = bios_loaded_;
        s.Value(from_file);
        const uint64_t own_file = core::StateStream::BiosId(bios_file_);
        uint64_t file = from_file ? own_file : 0u;
        if (s.version() >= core::StateStream::kBiosVersion) {
            s.Value(file);
        }
        if (s.loading()) {
            // An address inside one BIOS has no equivalent in another.
            if (from_file && in_bios_call && (own_file == 0u || file != own_file)) {
                s.Fail(kNeedsBiosFile);
                return;
            }
            UseBiosFile(from_file); // it may be in the middle of a call
        }
    }
    if (s.loading()) {
        attention_ = true;
        dma_paused_ = false;
        object_schedule_.line = 0xFFFFFFFFu;
        palette_written_ = true;
        oam_written_ = true;
        RefreshTimerEvent();
        RefreshDmaEvent();
        RefreshFastPages();
        RefreshAccessTimes(); // WAITCNT
    }
}

} // namespace emugbds::ingba
