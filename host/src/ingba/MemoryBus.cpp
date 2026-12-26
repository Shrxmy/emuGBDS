#include "emugbds/ingba/MemoryBus.h"
#include "emugbds/arm/ArmCpu.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/ingba/MemoryConstants.h"
#include "emugbds/ingba/VideoConstants.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace emugbds::ingba {
namespace {

// Timer prescalers 1/64/256/1024 as shifts; timers advance once per CPU step.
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

// Without a BIOS file, calls are emulated in Core and interrupts run this: the IRQ entry and exit
// that GBATEK documents ("BIOS Interrupt handling"), at its real addresses, so the handler sees the
// usual registers and stack and protected reads return the usual opcodes.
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
    return image;
}

} // namespace

bool MemoryBus::LoadBios(const std::filesystem::path& bios_path, std::string& error) {
    std::vector<uint8_t> bios_image;
    if (!core::ReadWholeFile(bios_path, bios_image, error)) {
        return false;
    }
    if (bios_image.size() != kBiosSize) {
        error = "GBA BIOS must be exactly 16 KiB: " + bios_path.u8string();
        return false;
    }

    bios_ = std::move(bios_image);
    bios_loaded_ = true;
    if (ewram_.empty()) {
        ewram_.assign(kEwramSize, 0);
    }
    if (iwram_.empty()) {
        iwram_.assign(kIwramSize, 0);
    }
    RefreshFastPages();
    return true;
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
    rtc_.Reset();
    gpio_data_ = 0u;
    gpio_direction_ = 0u;
    gpio_control_ = 0u;
    apu_.Reset();
    pending_timer_cycles_ = 0u;
    RefreshTimerOverflow();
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
    return open_bus_cpu_ != nullptr ? open_bus_cpu_->PrefetchedOpcode() : 0u;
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
            SetInterruptRequest(static_cast<uint16_t>(1u << (3u + timer)));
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

void MemoryBus::FlushTimersImpl() {
    const uint32_t cycles = pending_timer_cycles_;
    pending_timer_cycles_ = 0u;
    if (cycles != 0u) {
        AdvanceTimersNow(cycles);
    }
}

void MemoryBus::AdvanceTimers(uint32_t cycles) {
    const uint32_t total = pending_timer_cycles_ + cycles;
    pending_timer_cycles_ = 0u;
    if (total != 0u) {
        AdvanceTimersNow(total);
    }
}

void MemoryBus::AdvanceTimersNow(uint32_t cycles) {
    // An instruction can run past an overflow: stop there, so that sound samples after it have the new FIFO byte.
    while (cycles > cycles_to_next_timer_overflow_) {
        const uint32_t first = cycles_to_next_timer_overflow_;
        StepTimers(first);
        cycles -= first;
    }
    StepTimers(cycles);
}

// `cycles` do not go past an overflow, so the FIFO output levels are constant across them.
void MemoryBus::StepTimers(uint32_t cycles) {
    apu_.Advance(cycles, ReadIo16Direct(kSoundCntLAddress), ReadIo16Direct(kSoundCntHAddress),
        ReadIo16Direct(kSoundCntXAddress), Io16(kSoundBiasAddress));
    for (uint32_t timer = 0u; timer < timer_counters_.size(); ++timer) {
        const uint16_t control = timer_control_[timer];
        if (!CountsCycles(timer, control)) {
            continue;
        }

        const uint32_t shift = kPrescalerShifts[control & 0x3u];
        const uint64_t accumulated = static_cast<uint64_t>(timer_prescaler_phase_[timer]) + cycles;
        const uint32_t increments = static_cast<uint32_t>(accumulated >> shift);
        timer_prescaler_phase_[timer] = static_cast<uint32_t>(accumulated & ((1u << shift) - 1u));
        IncrementTimer(timer, increments);
    }
    RefreshTimerOverflow();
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
        const uint32_t ticks = 0x10000u - timer_counters_[timer];
        const uint32_t cycles = (ticks << kPrescalerShifts[control & 0x3u]) - timer_prescaler_phase_[timer];
        earliest = std::min(earliest, cycles);
    }
    return earliest;
}

uint32_t MemoryBus::CyclesUntilTimerOverflow() const noexcept {
    FlushTimers();
    return cycles_to_next_timer_overflow_;
}

void MemoryBus::TryStartImmediateDma(uint32_t control_high_address, uint8_t previous_control_high) {
    for (uint32_t channel = 0; channel < kDmaControlHighByteAddresses.size(); ++channel) {
        if (kDmaControlHighByteAddresses[channel] != control_high_address) {
            continue;
        }
        const uint32_t base = kDmaBaseAddresses[channel];
        const uint16_t control = ReadIo16Direct(base + 10u);
        if ((control & kDmaEnableBit) == 0u || (previous_control_high & 0x80u) != 0u) {
            return; // Only an enable edge (0 -> 1) starts a channel.
        }
        // The hardware copies SAD/DAD/CNT_L into internal counters and never writes them back,
        // so sound engines can restart a buffer just by toggling the enable bit.
        // Only DMA1-3 can read the cartridge and only DMA3 can write to it: the others lack address bit 27.
        dma_source_[channel] = ReadIo32Direct(base + 0u) & (channel == 0u ? 0x07FFFFFFu : 0x0FFFFFFFu);
        dma_destination_[channel] = ReadIo32Direct(base + 4u) & (channel == 3u ? 0x0FFFFFFFu : 0x07FFFFFFu);
        dma_count_[channel] = ReadIo16Direct(base + 8u);
        if ((control & kDmaStartTimingMask) != 0u) {
            return;
        }
        ExecuteDmaTransfer(channel, false);
        return;
    }
}


void MemoryBus::TriggerDmaTiming(uint32_t timing_code) {
    for (uint32_t channel = 0; channel < kDmaBaseAddresses.size(); ++channel) {
        const uint32_t control_address = kDmaBaseAddresses[channel] + 10u;
        const uint16_t control = ReadIo16Direct(control_address);
        if ((control & kDmaEnableBit) == 0u) {
            continue;
        }
        const uint32_t start_timing = (control >> 12u) & 0x3u;
        if (start_timing != timing_code || (timing_code == 0x3u && channel != 3u)) {
            continue;
        }
        ExecuteDmaTransfer(channel, true);
    }
}


void MemoryBus::StopVideoCaptureDma() noexcept {
    const uint32_t control_address = kDmaBaseAddresses[3] + 10u;
    const uint16_t control = ReadIo16Direct(control_address);
    if ((control & kDmaStartTimingMask) == kDmaStartTimingMask) {
        WriteIo16Direct(control_address, static_cast<uint16_t>(control & ~kDmaEnableBit));
    }
}


// DMA1/DMA2 in "special" timing serve whichever FIFO their destination names.
void MemoryBus::RequestSoundDma(uint32_t fifo) {
    const uint32_t fifo_address = fifo == 0u ? kFifoAAddress : kFifoBAddress;
    for (uint32_t channel = 1u; channel <= 2u; ++channel) {
        const uint32_t base = kDmaBaseAddresses[channel];
        const uint16_t control = ReadIo16Direct(base + 10u);
        if ((control & kDmaEnableBit) != 0u && ((control >> 12u) & 0x3u) == 0x3u &&
            dma_destination_[channel] == fifo_address) { // FIFO mode never moves the latched destination.
            ExecuteDmaTransfer(channel, true);
            return;
        }
    }
}


void MemoryBus::SetInterruptRequest(uint16_t flags) noexcept {
    const uint16_t current = ReadIo16Direct(kInterruptFlagAddress);
    WriteIo16Direct(kInterruptFlagAddress, static_cast<uint16_t>(current | flags));
}

void MemoryBus::AcknowledgeInterruptFlags(uint16_t flags) noexcept {
    const uint16_t current = ReadIo16Direct(kInterruptFlagAddress);
    WriteIo16Direct(kInterruptFlagAddress, static_cast<uint16_t>(current & ~flags));
}


void MemoryBus::ExecuteDmaTransfer(uint32_t channel, bool timed_trigger) {
    if (channel >= kDmaBaseAddresses.size()) {
        return;
    }

    const uint32_t base = kDmaBaseAddresses[channel];
    uint32_t source = dma_source_[channel];
    uint32_t destination = dma_destination_[channel];

    const uint32_t count = dma_count_[channel] & (channel == 3u ? 0xFFFFu : 0x3FFFu);
    uint16_t control = ReadIo16Direct(base + 10u);

    // Sound FIFO mode always moves 4 words to a fixed destination, ignoring count and width.
    const bool fifo_mode = timed_trigger && (channel == 1u || channel == 2u) &&
        ((control >> 12u) & 0x3u) == 0x3u;
    const bool word_transfer = fifo_mode || (control & kDmaTransfer32Bit) != 0u;
    const uint32_t unit_size = word_transfer ? 4u : 2u;
    uint32_t units = fifo_mode ? 4u : count;
    if (units == 0u) {
        units = (channel == 3u) ? 0x10000u : 0x4000u;
    }

    const uint32_t destination_control = (control >> 5u) & 0x3u;
    const uint32_t source_control = (control >> 7u) & 0x3u;
    const bool destination_reload = destination_control == 0x3u;

    auto compute_delta = [&](uint32_t mode, bool source_mode) -> int32_t {
        switch (mode) {
        case 0x0u:
            return static_cast<int32_t>(unit_size);
        case 0x1u:
            return -static_cast<int32_t>(unit_size);
        case 0x2u:
            return 0;
        case 0x3u:
            if (source_mode) {
                return static_cast<int32_t>(unit_size);
            }
            return static_cast<int32_t>(unit_size);
        default:
            return static_cast<int32_t>(unit_size);
        }
    };

    if (channel == 3u && InEepromWindow(destination)) {
        backup_.BeginEepromStream(units); // the chip decodes the command once all its bits arrive
    }
    // GBATEK "Transfer Rate/Timing": 2N+2(n-1)S+xI, x = 2, or 4 when both ends are in the cartridge.
    // shortcut: the data moves at once and the time passes afterwards, so a higher-priority channel
    // cannot cut into a running transfer; nothing but another DMA could tell.
    const auto& source_cost = access_times_.cost[(source >> 24u) & 15u][0];
    const auto& destination_cost = access_times_.cost[(destination >> 24u) & 15u][0];
    const auto in_cartridge = [](uint32_t address) { return address >= kRomBase; };
    dma_cycles_ += source_cost[0][word_transfer] + destination_cost[0][word_transfer] +
        (units - 1u) * (source_cost[1][word_transfer] + destination_cost[1][word_transfer]) +
        (in_cartridge(source) && in_cartridge(destination) ? 4u : 2u);
    const int32_t source_delta = compute_delta(source_control, true);
    const int32_t destination_delta = fifo_mode ? 0 : compute_delta(destination_control, false);

    for (uint32_t unit = 0u; unit < units; ++unit) {
        if (word_transfer) {
            const uint32_t value = Read32(source & ~3u);
            Write32(destination & ~3u, value);
        } else {
            const uint16_t value = Read16(source & ~1u);
            Write16(destination & ~1u, value);
        }

        source = static_cast<uint32_t>(static_cast<int64_t>(source) + source_delta);
        destination = static_cast<uint32_t>(static_cast<int64_t>(destination) + destination_delta);
    }

    // Repeats reload CNT_L, and DAD only in increment/reload mode.
    const bool repeat = (control & kDmaRepeatBit) != 0u;
    dma_source_[channel] = source;
    dma_destination_[channel] = (destination_reload && repeat) ? ReadIo32Direct(base + 4u) : destination;
    if (repeat) {
        dma_count_[channel] = ReadIo16Direct(base + 8u);
    }
    if ((control & kDmaIrqBit) != 0u) {
        SetInterruptRequest(static_cast<uint16_t>(1u << (8u + channel)));
    }

    const bool keep_enabled = timed_trigger && (control & kDmaRepeatBit) != 0u &&
        ((control & kDmaStartTimingMask) != 0u);
    if (!keep_enabled) {
        control = static_cast<uint16_t>(control & ~kDmaEnableBit);
    }
    WriteIo16Direct(base + 10u, control);
}


uint8_t MemoryBus::Read8(uint32_t address) const {
    if ((address >> 28u) == 0u) {
        if (const uint8_t* page = read_pages_[address >> arm::FastMemory::kPageShift]) {
            if ((gpio_control_ & 1u) == 0u || static_cast<uint32_t>(address - 0x080000C0u) >= 0x10u) {
                return page[address & arm::FastMemory::kPageMask];
            }
        }
        const uint32_t region = address >> 24u;
        if (region == 0x05u) {
            return palette_[address & (kPaletteSize - 1u)];
        }
        if (region == 0x07u) {
            return oam_[address & (kOamSize - 1u)];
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
        if (offset >= kIoSize ||
            ((kIoReadMask[word] | kIoReadMask[word + 1u]) == 0u && word * 2u != kMosaicAddress - kIoBase)) {
            return static_cast<uint8_t>(OpenBus() >> ((address & 3u) * 8u)); // nothing readable in the whole word
        }
        const uint8_t read_mask = static_cast<uint8_t>(kIoReadMask[offset >> 1u] >> ((offset & 1u) * 8u));
        if (offset >= 0x100u && offset < 0x110u) {
            FlushTimers();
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
            FlushTimers();
            return static_cast<uint8_t>((io_[offset] & 0x80u) | apu_.active_channels());
        }
        if (address >= kWaveRamAddress && address < kWaveRamAddress + 16u) {
            FlushTimers();
            return apu_.ReadWave(address - kWaveRamAddress);
        }
        return static_cast<uint8_t>(io_[offset] & read_mask);
    }
    case 0x05u:
        return palette_[address & (kPaletteSize - 1u)];
    case 0x06u:
        return vram_[NormalizeVramOffset(address)];
    case 0x07u:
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
    // VRAM: 96 KiB physical in a 128 KiB repeating aperture (pages 6-7 mirror pages 4-5).
    for (uint32_t p = 0x06000000u >> kShift; p < (0x07000000u >> kShift); ++p) {
        uint32_t idx = p & 7u;
        if (idx >= 6u) {
            idx -= 2u;
        }
        read_pages_[p] = vram_.data() + (idx << kShift);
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


// GBATEK "GBA Cart I/O Port (GPIO)": input bits of the data register come from the device (the RTC drives SIO).
uint8_t MemoryBus::ReadGpio(uint32_t address) const noexcept {
    if ((address & 1u) != 0u) {
        return 0u; // bits 4-15 read as zero
    }
    switch (address - 0x080000C4u) {
    case 0u: {
        const uint8_t from_rtc = rtc_.sio() ? CartRtc::kSio : 0u;
        return static_cast<uint8_t>(((gpio_data_ & gpio_direction_) | (from_rtc & ~gpio_direction_)) & 0x0Fu);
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
    rtc_.WritePins(static_cast<uint8_t>(gpio_data_ & gpio_direction_)); // only driven lines reach the RTC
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
    ++fast_memory_.revision;
}


uint32_t MemoryBus::AccessCycles(uint32_t address, uint32_t width, bool sequential, bool code) const {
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
        if (code && sequential && (waitcnt_ & 0x4000u) != 0u) {
            // shortcut: the prefetch buffer is modelled as always ahead of sequential opcode fetches.
            return width == 4u ? 2u : 1u;
        }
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
            uint16_t value;
            std::memcpy(&value, palette_.data() + (address & (kPaletteSize - 1u)), sizeof(value));
            return value;
        }
        if (region == 0x07u) {
            uint16_t value;
            std::memcpy(&value, oam_.data() + (address & (kOamSize - 1u)), sizeof(value));
            return value;
        }
    }
    return Read16Slow(address);
}


uint16_t MemoryBus::Read16Slow(uint32_t address) const {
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
            uint32_t value;
            std::memcpy(&value, palette_.data() + (address & (kPaletteSize - 1u)), sizeof(value));
            return value;
        }
        if (region == 0x07u) {
            uint32_t value;
            std::memcpy(&value, oam_.data() + (address & (kOamSize - 1u)), sizeof(value));
            return value;
        }
    }
    return Read32Slow(address);
}


uint32_t MemoryBus::Read32Slow(uint32_t address) const {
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
        if ((address >= kPsgFirstAddress && address < kFifoBAddress + 4u) ||
            (address >= kIoBase + 0x100u && address < kIoBase + 0x110u)) {
            FlushTimers();
        }
        uint32_t timer = 0u;
        bool high_byte = false;
        if (DecodeTimerCountAddress(address, timer, high_byte)) {
            const uint32_t byte_in_register = (address - (kIoBase + 0x100u)) & 0x3u;
            const uint32_t timer_base = kIoBase + 0x100u + (timer * 4u);
            if (!high_byte) {
                io_[address - kIoBase] = value;
                timer_reload_[timer] = ReadIo16Direct(timer_base);
            } else if (byte_in_register == 2u) {
                const bool was_enabled = (timer_control_[timer] & 0x0080u) != 0u;
                io_[address - kIoBase] = value;
                timer_control_[timer] = value;
                const bool is_enabled = (timer_control_[timer] & 0x0080u) != 0u;
                if (!was_enabled && is_enabled) {
                    timer_counters_[timer] = timer_reload_[timer];
                    timer_prescaler_phase_[timer] = 0u;
                } else if (was_enabled && !is_enabled) {
                    timer_prescaler_phase_[timer] = 0u;
                }
                timer_prescaler_phase_[timer] &= (1u << kPrescalerShifts[value & 3u]) - 1u; // a faster prescaler counts fewer bits
                RefreshTimerOverflow();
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
        if (address == kPostFlgAddress + 1u) {
            // HALTCNT is write-only. Bit 7 distinguishes STOP from HALT;
            // both suspend instruction execution while LCD timing continues.
            halt_requested_ = true;
            stop_requested_ = (value & 0x80u) != 0u;
            return;
        }
        if (address == kInterruptFlagAddress || address == kInterruptFlagAddress + 1u) {
            const uint16_t current_if = ReadIo16Direct(kInterruptFlagAddress);
            const uint16_t clear_mask = (address == kInterruptFlagAddress)
                ? static_cast<uint16_t>(value)
                : static_cast<uint16_t>(static_cast<uint16_t>(value) << 8u);
            WriteIo16Direct(kInterruptFlagAddress, static_cast<uint16_t>(current_if & ~clear_mask));
            return;
        }

        if (address == kPostFlgAddress) {
            postflg_ = value;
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
        } else if (address == kDispStatAddress + 1u) {
            vcount_target_written_ = true;
            lcd_written_ = true;
        }
        const bool affine_reference = address - kBg2AffineAddress < 0x20u && (address & 8u) != 0u;
        if (address - kIoBase < previous_video_registers_.size() && (address & ~3u) != kDispStatAddress && !video_written_ &&
            (value != io_[address - kIoBase] || affine_reference)) {
            std::copy_n(io_.begin(), previous_video_registers_.size(), previous_video_registers_.begin());
            previous_affine_written_ = std::exchange(affine_written_, uint8_t{0u});
            video_written_ = true;
            lcd_written_ = true;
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
        TryStartImmediateDma(address, previous);
        return;
    }
    if (address >= kPaletteBase && address < kPaletteBase + 0x01000000u) {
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
        if (offset >= object_tile_boundary) {
            return; // Byte writes to OBJ tile memory are ignored.
        }
        const uint32_t aligned_address = address & ~1u;
        vram_[NormalizeVramOffset(aligned_address)] = value;
        vram_[NormalizeVramOffset(aligned_address + 1u)] = value;
        return;
    }
    if (address >= kOamBase && address < kOamBase + 0x01000000u) {
        return; // OAM accepts only halfword and word writes.
    }
    if (address >= kSaveBase && address < kSaveEnd) {
        backup_.Write8(address - kSaveBase, value);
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
            palette_written_ = true;
            std::memcpy(&palette_[address & (kPaletteSize - 1u)], &value, sizeof(value));
            return;
        }
        if (region == 0x06u) {
            std::memcpy(&vram_[NormalizeVramOffset(address)], &value, sizeof(value));
            return;
        }
        if (region == 0x07u) {
            oam_written_ = true;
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
            palette_written_ = true;
            std::memcpy(&palette_[address & (kPaletteSize - 1u)], &value, sizeof(value));
            return;
        }
        if (region == 0x06u) {
            std::memcpy(&vram_[NormalizeVramOffset(address)], &value, sizeof(value));
            return;
        }
        if (region == 0x07u) {
            oam_written_ = true;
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



void MemoryBus::SyncState(core::StateStream& s) {
    FlushTimers();
    ForgetVideoWrites();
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
    s.Value(vcount_target_written_);
    s.Value(timer_reload_);
    s.Value(timer_counters_);
    s.Value(timer_control_);
    s.Value(timer_prescaler_phase_);
    s.Value(dma_source_);
    s.Value(dma_destination_);
    s.Value(dma_count_);
    s.Value(cpu_in_bios_);
    s.Value(bios_latch_);
    if (s.version() >= 7u) {
        s.Value(affine_written_);
        s.Value(dma_cycles_);
    } else if (s.loading()) {
        affine_written_ = 0u;
        dma_cycles_ = 0u;
    }
    if (s.version() >= 8u) {
        s.Value(stop_requested_);
    } else if (s.loading()) {
        stop_requested_ = false;
    }
    apu_.SyncState(s);
    rtc_.SyncState(s);
    backup_.SyncState(s);
    if (s.loading()) {
        lcd_written_ = vcount_target_written_;
        pending_timer_cycles_ = 0u;
        palette_written_ = true;
        oam_written_ = true;
        RefreshTimerOverflow();
        RefreshFastPages();
        RefreshAccessTimes(); // WAITCNT
    }
}

} // namespace emugbds::ingba
