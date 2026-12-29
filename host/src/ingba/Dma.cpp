#include "emugbds/ingba/MemoryBus.h"
#include "emugbds/arm/ArmCpu.h"
#include "emugbds/ingba/MemoryConstants.h"
#include "emugbds/ingba/VideoConstants.h"

#include <algorithm>

// DMA (GBATEK "GBA DMA Transfers"), one unit at a time: time passes between units, and a channel of higher priority cuts in.

namespace emugbds::ingba {
namespace {

constexpr uint32_t kStartDelay = 3u; // from the trigger until the channel has the bus
constexpr uint32_t kHBlankDelay = 4u; // nba-emu's hw-test ppu/status-irq-dma and mGBA's "DMA Prefetch" agree on it
constexpr uint32_t kVideoCaptureDelay = 6u;
constexpr uint32_t kHBlankTiming = 2u;
constexpr uint32_t kHandBackCycles = 2u; // from the last transfer until the CPU goes on
constexpr uint32_t kVideoCaptureTiming = 3u;

uint32_t LowestChannel(uint32_t channels) noexcept {
    uint32_t channel = 0u;
    while ((channels & (1u << channel)) == 0u) {
        ++channel;
    }
    return channel;
}

bool InRom(uint32_t address) noexcept { return address >= kRomBase && address < kSaveBase; }

} // namespace

void MemoryBus::OnDmaControlWrite(uint32_t channel, uint8_t previous_control_high) {
    const uint32_t base = kDmaBaseAddresses[channel];
    const uint16_t control = ReadIo16Direct(base + 10u);
    if ((control & kDmaEnableBit) == 0u) {
        dma_due_[channel] = kNever;
        dma_ready_ = static_cast<uint8_t>(dma_ready_ & ~(1u << channel));
        dma_remaining_[channel] = 0u;
        video_capture_ = video_capture_ && channel != 3u;
        RefreshDmaEvent();
        return;
    }
    if ((previous_control_high & 0x80u) != 0u) {
        return; // only an enable edge (0 -> 1) starts a channel
    }
    // The hardware copies SAD/DAD/CNT_L into internal counters and never writes them back,
    // so sound engines can restart a buffer just by toggling the enable bit.
    // Only DMA1-3 can read the cartridge and only DMA3 can write to it: the others lack address bit 27.
    dma_source_[channel] = ReadIo32Direct(base + 0u) & (channel == 0u ? 0x07FFFFFFu : 0x0FFFFFFFu);
    dma_destination_[channel] = ReadIo32Direct(base + 4u) & (channel == 3u ? 0x0FFFFFFFu : 0x07FFFFFFu);
    dma_count_[channel] = ReadIo16Direct(base + 8u);
    dma_timed_ = static_cast<uint8_t>(dma_timed_ & ~(1u << channel));
    if ((control & kDmaStartTimingMask) == 0u) {
        RequestDma(channel, kStartDelay);
    }
}


void MemoryBus::RequestDma(uint32_t channel, uint32_t delay) noexcept {
    if (dma_due_[channel] == kNever && (dma_ready_ & (1u << channel)) == 0u) { // else it is still busy with the last one
        dma_due_[channel] = now_ + delay;
        attention_ = true;
        RefreshDmaEvent();
    }
}


void MemoryBus::RefreshDmaEvent() noexcept {
    dma_event_ = std::min({dma_due_[0], dma_due_[1], dma_due_[2], dma_due_[3]});
    RefreshNextEvent();
}


void MemoryBus::TriggerDmaTiming(uint32_t timing_code) {
    for (uint32_t channel = 0u; channel < kDmaBaseAddresses.size(); ++channel) {
        const uint16_t control = ReadIo16Direct(kDmaBaseAddresses[channel] + 10u);
        if ((control & kDmaEnableBit) != 0u && ((control >> 12u) & 3u) == timing_code &&
            (timing_code != kVideoCaptureTiming || (channel == 3u && video_capture_))) {
            dma_timed_ = static_cast<uint8_t>(dma_timed_ | (1u << channel));
            RequestDma(channel, timing_code == kVideoCaptureTiming ? kVideoCaptureDelay : timing_code == kHBlankTiming ? kHBlankDelay : kStartDelay);
        }
    }
}


// nba-emu's hw-test ppu/status-irq-dma and exact-timing: when DMA3 is set up in line 0 or later, it waits for the next frame.
void MemoryBus::StartVideoCapture() noexcept {
    constexpr uint16_t kVideoCapture = kDmaEnableBit | kDmaStartTimingMask;
    video_capture_ = (ReadIo16Direct(kDmaBaseAddresses[3] + 10u) & kVideoCapture) == kVideoCapture;
}


void MemoryBus::StopVideoCapture() noexcept {
    const uint32_t control_address = kDmaBaseAddresses[3] + 10u;
    if (video_capture_) {
        WriteIo16Direct(control_address, static_cast<uint16_t>(ReadIo16Direct(control_address) & ~kDmaEnableBit));
        video_capture_ = false;
    }
}


// DMA1/DMA2 in "special" timing serve whichever FIFO their destination names.
void MemoryBus::RequestSoundDma(uint32_t fifo) {
    const uint32_t fifo_address = fifo == 0u ? kFifoAAddress : kFifoBAddress;
    for (uint32_t channel = 1u; channel <= 2u; ++channel) {
        const uint16_t control = ReadIo16Direct(kDmaBaseAddresses[channel] + 10u);
        if ((control & kDmaEnableBit) != 0u && ((control >> 12u) & 3u) == 3u &&
            dma_destination_[channel] == fifo_address) { // FIFO mode never moves the latched destination.
            dma_timed_ = static_cast<uint8_t>(dma_timed_ | (1u << channel));
            RequestDma(channel, kStartDelay);
            return;
        }
    }
}


void MemoryBus::RunDma() {
    const uint64_t begin = now_;
    dma_began_ = begin;
    if (!dma_running_) {
        dma_running_ = true;
        dma_last_ = kNoChannel;
    }
    while (dma_ready_ != 0u && !dma_paused_) {
        StepDma(LowestChannel(dma_ready_));
    }
    if (dma_ready_ == 0u) {
        Elapse(kHandBackCycles);
        dma_running_ = false;
        dma_drives_bus_ = true;
    }
    if (cpu_ != nullptr) {
        cpu_->OnDma(static_cast<uint32_t>(now_ - begin));
    }
}


uint32_t MemoryBus::ReadDmaUnit(uint32_t channel, uint32_t source, bool wide) {
    if (source >= kEwramBase) { // DMA does not reach the BIOS: the last value is still there
        dma_latch_[channel] = wide ? Read32(source & ~3u) : Read16(source & ~1u) * 0x00010001u;
    }
    return dma_latch_[channel];
}


// One unit of a transfer, or as many as nothing can happen in between.
void MemoryBus::StepDma(uint32_t channel) {
    const uint16_t control = ReadIo16Direct(kDmaBaseAddresses[channel] + 10u);
    // Sound FIFO mode always moves 4 words to a fixed destination, ignoring count and width.
    const bool fifo = (channel == 1u || channel == 2u) && ((control >> 12u) & 3u) == 3u;
    const bool wide = fifo || (control & kDmaTransfer32Bit) != 0u;
    uint32_t& source = dma_source_[channel];
    uint32_t& destination = dma_destination_[channel];
    uint32_t& remaining = dma_remaining_[channel];
    if (remaining == 0u) {
        const uint32_t mask = channel == 3u ? 0xFFFFu : 0x3FFFu;
        const uint32_t count = dma_count_[channel] & mask;
        remaining = fifo ? 4u : count == 0u ? mask + 1u : count;
        if (channel == 3u && InEepromWindow(destination)) {
            backup_.BeginEepromStream(remaining); // the chip decodes the command once all its bits arrive
        }
    }

    const uint32_t size = wide ? 4u : 2u;
    const auto step = [size](uint32_t mode) { // increment, decrement, fixed, increment (and reload)
        return mode == 1u ? 0u - size : mode == 2u ? 0u : size;
    };
    const uint32_t source_step = step((control >> 7u) & 3u);
    const uint32_t destination_step = fifo ? 0u : step((control >> 5u) & 3u);
    const bool first = dma_last_ != channel;
    dma_last_ = static_cast<uint8_t>(channel);
    if (first) {
        dma_rom_address_ = 0u;
    }

    // Between plain memories nobody can tell when each unit moved, up to the next event.
    const auto plain = [this](uint32_t address) {
        const uint32_t region = address >> 24u;
        return region == 2u || region == 3u || (region >= 5u && region <= 7u && !VideoMemoryBusy());
    };
    const bool rom_burst = InRom(source) && dma_rom_address_ != 0u && (dma_rom_address_ & 0x1FFFFu) != 0u && !InEepromWindow(source);
    if (!first && remaining > 1u && (rom_burst || plain(source)) && plain(destination)) {
        const uint32_t unit = access_times_.cost[source >> 24u][0][1][wide ? 1 : 0] + access_times_.cost[destination >> 24u][0][1][wide ? 1 : 0];
        uint32_t units = std::min(remaining, (CyclesToNextEvent() - 1u) / unit);
        if (rom_burst) {
            units = std::min(units, (0x20000u - (dma_rom_address_ & 0x1FFFFu)) / size); // up to the next N cycle
            if (source_step != size) {
                units = std::min(units, (source & 0x00FFFFFFu) / size); // it may run out of the cartridge
            }
        }
        if (units > 1u) {
            uint32_t rom_address = dma_rom_address_;
            for (uint32_t i = 0u; i < units; ++i, source += source_step, destination += destination_step, rom_address += size) {
                const uint32_t value = ReadDmaUnit(channel, rom_burst ? rom_address : source, wide);
                if (wide) {
                    Write32(destination & ~3u, value);
                } else {
                    Write16(destination & ~1u, static_cast<uint16_t>(value));
                }
            }
            if (rom_burst) {
                dma_rom_address_ = rom_address;
            }
            remaining -= units;
            Elapse(units * unit);
            if (remaining == 0u) {
                FinishDma(channel);
            }
            return;
        }
    }

    // As with the CPU, an access happens in its last cycle.
    const uint32_t read_address = BeginDmaAccess(source, wide, first);
    const uint32_t value = ReadDmaUnit(channel, read_address, wide);
    Elapse(1u);
    const uint32_t write_address = BeginDmaAccess(destination, wide, first);
    if (wide) {
        Write32(write_address & ~3u, value);
    } else {
        Write16(write_address & ~1u, static_cast<uint16_t>(value >> ((write_address & 2u) * 8u)));
    }
    source += source_step;
    destination += destination_step;
    --remaining;
    Elapse(1u);
    if (remaining == 0u) {
        FinishDma(channel);
    }
}


// Up to the last cycle of an access; returns the address it goes to.
uint32_t MemoryBus::BeginDmaAccess(uint32_t address, bool wide, bool first) {
    bool sequential = !first;
    if (address >= kRomBase) {
        if (cpu_ != nullptr) {
            Elapse(cpu_->OnCartridgeDma(static_cast<uint32_t>(now_ - dma_began_) + 1u));
        }
        if (address < kSaveBase) {
            // The cartridge gets one address and counts on by itself, whatever the channel does, even from reads to writes.
            sequential = dma_rom_address_ != 0u && (dma_rom_address_ & 0x1FFFFu) != 0u;
            address = dma_rom_address_ != 0u ? dma_rom_address_ : address & ~(wide ? 3u : 1u);
            dma_rom_address_ = address + (wide ? 4u : 2u);
        }
    }
    Elapse(access_times_.cost[(address >> 24u) & 15u][0][sequential ? 1 : 0][wide ? 1 : 0] - 1u);
    return address;
}


void MemoryBus::FinishDma(uint32_t channel) noexcept {
    const uint32_t base = kDmaBaseAddresses[channel];
    const uint16_t control = ReadIo16Direct(base + 10u);
    const uint8_t bit = static_cast<uint8_t>(1u << channel);
    dma_ready_ = static_cast<uint8_t>(dma_ready_ & ~bit);
    if ((control & kDmaIrqBit) != 0u) {
        SetInterruptRequest(static_cast<uint16_t>(1u << (8u + channel)));
    }
    // Repeats reload CNT_L, and DAD only in increment/reload mode.
    if ((control & kDmaRepeatBit) != 0u) {
        dma_count_[channel] = ReadIo16Direct(base + 8u);
        if (((control >> 5u) & 3u) == 3u) {
            dma_destination_[channel] = ReadIo32Direct(base + 4u) & (channel == 3u ? 0x0FFFFFFFu : 0x07FFFFFFu);
        }
        if ((dma_timed_ & bit) != 0u && (control & kDmaStartTimingMask) != 0u) {
            return; // waits for the next one
        }
    }
    WriteIo16Direct(base + 10u, static_cast<uint16_t>(control & ~kDmaEnableBit));
}

} // namespace emugbds::ingba
