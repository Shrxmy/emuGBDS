#include "emugbds/inds/Io.h"
#include "emugbds/core/StateStream.h"

#include "emugbds/arm/ArmCpu.h"
#include "emugbds/inds/MemoryBus.h"

#include <algorithm>

namespace emugbds::inds {
namespace {

constexpr uint32_t kDispStat = 0x04000004u;  // + VCOUNT in the upper half
constexpr uint32_t kEngineA = 0x04000000u;   // 2D engine registers (ARM9); engine B at +1000h
constexpr uint32_t kEngineB = 0x04001000u;
constexpr uint32_t kDmaFirst = 0x040000B0u;
constexpr uint32_t kDmaLast = 0x040000DCu;
constexpr uint32_t kDmaFillFirst = 0x040000E0u;
constexpr uint32_t kDmaFillLast = 0x040000ECu;
constexpr uint32_t kTimerFirst = 0x04000100u;
constexpr uint32_t kTimerLast = 0x0400010Cu;
constexpr uint32_t kKeyInput = 0x04000130u;  // KEYINPUT | KEYCNT << 16
constexpr uint32_t kRcntExtKey = 0x04000134u; // RCNT | EXTKEYIN << 16 (ARM7)
constexpr uint32_t kIpcSync = 0x04000180u;
constexpr uint32_t kIpcFifoCnt = 0x04000184u;
constexpr uint32_t kIpcFifoSend = 0x04000188u;
constexpr uint32_t kIpcFifoRecv = 0x04100000u;
constexpr uint32_t kCardFirst = 0x040001A0u;  // AUXSPI, ROMCTRL, command, KEY2 seeds
constexpr uint32_t kCardLast = 0x040001B8u;
constexpr uint32_t kRomCtrl = 0x040001A4u;
constexpr uint32_t kCardData = 0x04100010u;
constexpr uint32_t kSpi = 0x040001C0u;       // SPICNT | SPIDATA << 16 (ARM7)
constexpr uint32_t kExmem = 0x04000204u;      // EXMEMCNT | WIFIWAITCNT << 16 (ARM7)
constexpr uint32_t kIme = 0x04000208u;
constexpr uint32_t kIe = 0x04000210u;
constexpr uint32_t kIf = 0x04000214u;
constexpr uint32_t kVramCntAD = 0x04000240u;  // ARM9 VRAMCNT_A-D; ARM7 VRAMSTAT | WRAMSTAT << 8
constexpr uint32_t kVramCntEG = 0x04000244u;  // ARM9 VRAMCNT_E-G | WRAMCNT << 24
constexpr uint32_t kVramCntHI = 0x04000248u;  // ARM9 VRAMCNT_H-I
constexpr uint32_t kPostFlg = 0x04000300u;    // POSTFLG | HALTCNT << 8 (ARM7)
constexpr uint32_t kPowCnt = 0x04000304u;
constexpr uint32_t kRtc = 0x04000138u;       // ARM7 RTC lines (low half)
constexpr uint32_t kRcntSi = 1u << 2;
constexpr uint32_t kRcntSiOutput = 1u << 6;
constexpr uint32_t kMathFirst = 0x04000280u; // ARM9 divider and square root
constexpr uint32_t kMathLast = 0x040002BCu;
constexpr uint32_t kSoundFirst = 0x04000400u; // ARM7 sound channels, control, bias, capture
constexpr uint32_t kSoundLast = 0x0400051Cu;
constexpr uint32_t kWifiFirst = 0x04800000u; // ARM7 wireless (registers and Wifi RAM)
constexpr uint32_t kWifiLast = 0x0480FFFCu;
constexpr uint32_t kGxFifoIrq = 1u << 21;

constexpr uint16_t kDispStatWritable = 0xFFB8u; // IRQ enables, LYC bit 8, LYC
constexpr uint16_t kKeysReleased = 0x03FFu;
constexpr uint16_t kExtKeysReleased = 0x007Fu; // X, Y, debug, and pen up
constexpr uint16_t kExtPenUp = 1u << 6;
constexpr uint16_t kExtLidClosed = 1u << 7;
constexpr uint32_t kDmaEnable = 1u << 31;
constexpr uint32_t kDmaStartOfDisplay = 3u; // ARM9 start mode

bool EngineRegister(uint32_t address) noexcept {
    return (address >= kEngineA && address < kEngineA + Engine2d::kRegisterBytes) ||
        (address >= kEngineB && address < kEngineB + Engine2d::kRegisterBytes);
}

// The length of the loop when the ARM code at the PC, an LDR whose register gets `value`, leads back to itself and does nothing
// else on the way; else 0.
// shortcut: knows the tests and branches of Nintendo's card library; a loop that does more, or a Thumb one, runs in full.
uint32_t LoopBytes(const arm::CpuState& state, const arm::IBus& code, uint32_t value) noexcept {
    const uint32_t start = state.r[15];
    const uint32_t load = code.Read32(start);
    const uint32_t base = (load >> 16u) & 0xFu;
    const uint32_t loaded = (load >> 12u) & 0xFu;
    if (state.thumb || (load & 0xFF700000u) != 0xE5100000u || loaded == base || loaded == 15u) {
        return 0u;
    }
    bool tested = false;
    uint32_t result = 0u;
    uint32_t pc = start + 4u;
    for (int i = 0; i < 12; ++i, pc += 4u) {
        const uint32_t op = code.Read32(pc);
        const uint32_t condition = op >> 28u;
        if (condition != 0xEu) {
            if (!tested || (condition != 0u && condition != 1u)) { // EQ, NE
                return 0u;
            }
            if ((result == 0u) != (condition == 0u)) {
                continue;
            }
        }
        if ((op & 0x0F000000u) == 0x0A000000u) { // B
            const uint32_t target = pc + 8u + static_cast<uint32_t>(static_cast<int32_t>(op << 8u) >> 6);
            if (target <= pc) {
                return target == start ? pc + 4u - start : 0u;
            }
            pc = target - 4u;
            continue;
        }
        const uint32_t to = (op >> 12u) & 0xFu;
        const bool tst = (op & 0x0FF00000u) == 0x03100000u;
        const bool ands = (op & 0x0FF00000u) == 0x02100000u;
        if ((!tst && !ands) || ((op >> 16u) & 0xFu) != loaded || (ands && (to == base || to == 15u))) {
            return 0u;
        }
        const uint32_t rotate = (op >> 7u) & 0x1Eu;
        result = value & (((op & 0xFFu) >> rotate) | ((op & 0xFFu) << ((32u - rotate) & 31u)));
        tested = true;
        if (ands && to == loaded) {
            value = result;
        }
    }
    return 0u;
}

} // namespace

bool Io::ReadDsiWord(int cpu, uint32_t address, uint32_t mask, uint32_t& value) {
    if (cpu == 0 && address >= 0x04004300u && address < 0x04004340u) {
        // A stopped Teak has an empty write FIFO and no outstanding transfers.
        value = address == 0x0400430Cu ? 0x1D00u : dsi_->dsp[(address - 0x04004300u) / 4];
        return true;
    }
    if (cpu == 0 && address >= 0x04004200u && address <= 0x04004218u) {
        value = dsi_->cam.ReadWord(address - 0x04004200u);
        return true;
    }
    if (cpu == 1) {
        if (address == 0x04004600u || address == 0x04004604u || address == 0x04004700u) {
            value = address == 0x04004600u ? dsi_->mic | 0x100u : address == 0x04004700u ? dsi_->sound_ext : 0;
            return true;
        }
        if (address == 0x04004C00u || address == 0x04004C04u) {
            const uint32_t dir = (dsi_->gpio >> 8) & 0xFFu;
            value = address == 0x04004C00u ? (dsi_->gpio & 0xFFFFFF00u) | ((~dir | dsi_->gpio) & 0xD7u) : dsi_->gpio_wifi;
            return true;
        }
        if (address >= 0x04004A00u && address < 0x04004C00u) {
            value = dsi_->sdio.ReadWord(address - 0x04004A00u, mask);
            ServiceDsi(); return true;
        }
        if (address >= 0x04004400u && address < 0x04004500u) {
            value = dsi_->aes.ReadWord(address - 0x04004400u);
            ServiceDsi(); return true;
        }
        if (address == 0x04004500u) { value = dsi_->i2c.ReadWord(); return true; }
        if (address >= 0x04004800u && address < 0x04004A00u) {
            value = dsi_->sdmmc.ReadWord(address - 0x04004800u, mask);
            ServiceDsi(); return true;
        }
        if (address >= 0x04004D00u && address <= 0x04004D08u) {
            value = 0;
            const auto* nand = memory_.dsi_nand();
            if (address < 0x04004D08u && !(memory_.ReadDsiMemoryControl(1, 0x04004000u) & 0x400u) && nand && nand->identity()) {
                const auto& id = nand->identity()->console;
                for (unsigned i = 0; i < 4; ++i) value |= uint32_t(id[address - 0x04004D00u + i]) << (i * 8);
            }
            return true;
        }
    }
    if (cpu == 1 && (address == 0x04000218u || address == 0x0400021Cu)) {
        value = address == 0x04000218u ? dsi_->ie2 : dsi_->if2;
        return true;
    }
    if (address >= 0x04004000u && address <= 0x04004060u) {
        value = 0;
        const bool unlocked = (dsi_->scfg[cpu][2] & 0x80000000u) != 0;
        if (!unlocked) {
            return true;
        }
        if (address == 0x04004000u || address >= 0x04004040u) {
            value = memory_.ReadDsiMemoryControl(cpu, address);
        } else if (address <= 0x04004024u) {
            const unsigned index = (address - 0x04004000u) / 4u;
            value = dsi_->scfg[cpu][index];
            if (index == 1 && cpu == 0) {
                value = (value & ~0x80u) | (dsi_->scfg[1][1] & 0x80u);
            } else if (index == 2) {
                const uint32_t shared = cpu == 0 ? 0x03000000u : 0x0000F080u;
                value = (value & ~shared) | (dsi_->scfg[1 - cpu][index] & shared);
            } else if (index == 4) {
                value = (dsi_->scfg[1][4] & ~0x11u) | (memory_.HasNdsRom() ? 0x10u : 0x11u);
                if (cpu == 0) {
                    value &= 0xFFFFu;
                }
            }
        }
        return true;
    }
    if (address >= 0x04004100u && address <= 0x04004170u) {
        value = 0;
        if (!(dsi_->scfg[cpu][2] & (1u << 16))) {
            return true;
        }
        if (address == 0x04004100u) {
            value = dsi_->ndmagcnt[cpu];
        } else {
            const unsigned offset = address - 0x04004104u;
            value = dsi_->ndma[cpu][offset / 0x1Cu].regs[(offset % 0x1Cu) / 4];
        }
        return true;
    }
    return false;
}

bool Io::WriteDsiWord(int cpu, uint32_t address, uint32_t value, uint32_t mask) {
    if (cpu == 0 && address >= 0x04004300u && address < 0x04004340u) {
        if (address == 0x04004308u || address == 0x04004310u || address == 0x04004314u ||
            address == 0x04004320u || address == 0x04004328u || address == 0x04004330u) {
            auto& reg = dsi_->dsp[(address - 0x04004300u) / 4];
            reg = Merge(reg, value, mask & (address == 0x04004308u ? 0xEFDFu : 0xFFFFu));
        }
        return true;
    }
    if (cpu == 0 && address >= 0x04004200u && address <= 0x04004218u) {
        dsi_->cam.WriteWord(address - 0x04004200u, value, mask);
        ServiceDsi();
        return true;
    }
    if (cpu == 1) {
        if (address == 0x04004600u || address == 0x04004604u || address == 0x04004700u) {
            if (address == 0x04004600u) dsi_->mic = Merge(dsi_->mic, value, mask & 0xE00Fu);
            if (address == 0x04004700u) dsi_->sound_ext = Merge(dsi_->sound_ext, value, mask & ((dsi_->sound_ext & 0x8000u) ? 0xC00Fu : 0xE00Fu));
            return true;
        }
        if (address == 0x04004C00u || address == 0x04004C04u) {
            const auto inputs = [&]() { return (~(dsi_->gpio >> 8) | dsi_->gpio) & 0xD7u; };
            const uint32_t before = inputs();
            auto& reg = address == 0x04004C00u ? dsi_->gpio : dsi_->gpio_wifi;
            reg = Merge(reg, value, mask & (address == 0x04004C00u ? 0xF7F7F7F7u : 0x101u));
            const uint32_t after = inputs(), rising = dsi_->gpio >> 16, enabled = dsi_->gpio >> 24;
            RequestIrq2((before ^ after) & ((after & rising) | (before & ~rising)) & enabled);
            return true;
        }
        if (address >= 0x04004A00u && address < 0x04004C00u) {
            dsi_->sdio.WriteWord(address - 0x04004A00u, value, mask, nullptr);
            ServiceDsi(); return true;
        }
        if (address >= 0x04004400u && address < 0x04004500u) {
            dsi_->aes.WriteWord(address - 0x04004400u, value, mask);
            ServiceDsi(); return true;
        }
        if (address == 0x04004500u) {
            dsi_->i2c.WriteWord(value, mask); ServiceDsi(); return true;
        }
        if (address >= 0x04004800u && address < 0x04004A00u) {
            dsi_->sdmmc.WriteWord(address - 0x04004800u, value, mask, memory_.dsi_nand());
            ServiceDsi(); return true;
        }
        if (address >= 0x04004D00u && address <= 0x04004D08u) return true;
    }
    if (cpu == 1 && (address == 0x04000218u || address == 0x0400021Cu)) {
        if (address == 0x04000218u) {
            dsi_->ie2 = Merge(dsi_->ie2, value, mask);
        } else {
            dsi_->if2 &= ~(value & mask);
        }
        irq2_pending_ = dsi_->ie2 & dsi_->if2;
        return true;
    }
    if (address >= 0x04004000u && address <= 0x04004060u) {
        if (!(dsi_->scfg[cpu][2] & 0x80000000u)) {
            return true;
        }
        if (address == 0x04004000u || address >= 0x04004040u) {
            memory_.WriteDsiMemoryControl(cpu, address, value, mask);
        } else if (address <= 0x04004024u) {
            const unsigned index = (address - 0x04004000u) / 4u;
            auto& reg = dsi_->scfg[cpu][index];
            switch (index) {
            case 1: // ARM9: CLK/RST; ARM7: CLK/JTAG. Shared WRAM clock is ARM7-owned.
                mask &= cpu == 0 ? 0x00010107u : 0x01030187u;
                reg = Merge(reg, value, mask);
                if (cpu == 0) {
                    arm9_clock_shift_ = (reg & 1u) ? 2u : 1u;
                }
                break;
            case 2:
                mask &= cpu == 0 ? 0x8007F19Fu : 0x93FF0F07u;
                reg = Merge(reg, value, mask);
                if (cpu == 0) {
                    memory_.SetDsiRamMode((reg >> 14u) & 3u);
                } else {
                    memory_.SetDsiWramEnabled((reg & (1u << 25)) != 0);
                }
                break;
            case 4: // Gamecard power and insertion delay are controlled by ARM7.
                if (cpu == 1) {
                    reg = Merge(reg, value, mask & 0xFFFF800Cu);
                    if ((reg & 0xCu) == 0xCu) {
                        reg &= ~0xCu;
                    }
                }
                break;
            case 8: // Wifi control is shared; firmware programs it from ARM7.
                if (cpu == 1) {
                    dsi_->scfg[0][8] = reg = Merge(reg, value, mask & 1u);
                }
                break;
            default: break; // SCFG_OP is the hardware's read-only operating mode.
            }
        }
        return true;
    }
    if (address >= 0x04004100u && address <= 0x04004170u) {
        if (!(dsi_->scfg[cpu][2] & (1u << 16))) {
            return true;
        }
        if (address == 0x04004100u) {
            dsi_->ndmagcnt[cpu] = Merge(dsi_->ndmagcnt[cpu], value, mask & 0x800F0000u);
        } else {
            const unsigned offset = address - 0x04004104u;
            const unsigned index = offset / 0x1Cu, field = (offset % 0x1Cu) / 4u;
            auto& channel = dsi_->ndma[cpu][index];
            constexpr std::array<uint32_t, 7> masks{0xFFFFFFFCu, 0xFFFFFFFCu, 0x0FFFFFFFu,
                0x00FFFFFFu, 0x0003FFFFu, 0xFFFFFFFFu, 0xFF0FFC00u};
            const uint32_t old = channel.regs[field];
            channel.regs[field] = Merge(old, value, mask & masks[field]);
            if (field == 6 && !(old & 0x80000000u) && (channel.regs[6] & 0x80000000u)) {
                channel.source = channel.regs[0];
                channel.destination = channel.regs[1];
                channel.remaining = channel.regs[2] ? channel.regs[2] : 0x10000000u;
                if ((channel.regs[6] >> 24u) & 0x10u) {
                    RunNdma(cpu, index);
                }
                // Peripheral requests are levels: the FIFO may already be ready
                // when software finally arms its channel.
                ServiceDsi();
            }
        }
        return true;
    }
    return false;
}

void Io::ServiceDsi() {
    if (dsi_->servicing || running_ndma_) {
        dsi_->service_again = true;
        return;
    }
    dsi_->servicing = true;
    do {
        dsi_->service_again = false;
        if (dsi_->aes.TakeIrq()) RequestIrq2(1u << 12);
        if (dsi_->i2c.TakeIrq()) RequestIrq2(1u << 13);
        if (dsi_->sdmmc.TakeIrq()) RequestIrq2(1u << 8);
        dsi_->sdio.RefreshCardIrq();
        if (dsi_->sdio.TakeIrq()) RequestIrq2(1u << 10);
        if (dsi_->sdio.TakeCardIrq()) RequestIrq2(1u << 11);
        if (dsi_->aes.OutputRequest()) TriggerNdma(1, 11);
        if (dsi_->aes.InputRequest()) TriggerNdma(1, 10);
        if (dsi_->sdmmc.DmaRequest()) TriggerNdma(1, 8);
        if (dsi_->sdio.DmaRequest()) TriggerNdma(1, 9);
        if (dsi_->cam.DmaRequest()) TriggerNdma(0, 11);
        if (dsi_->cam.TakeIrq()) cpus_[0].iflags |= 1u << 25u;
    } while (dsi_->service_again);
    dsi_->servicing = false;
}

void Io::AdvanceDsiCameraLine() {
    if (!dsi_) return;
    const auto sensor = dsi_->i2c.camera_output();
    dsi_->cam.OnScanline(sensor.width, sensor.height);
    ServiceDsi();
}

void Io::RequestIrq2(uint32_t bits) noexcept {
    if (dsi_) {
        dsi_->if2 |= bits;
        irq2_pending_ = dsi_->ie2 & dsi_->if2;
    }
}

void Io::TriggerNdma(int cpu, uint32_t mode) {
    if (!dsi_ || cpu < 0 || cpu > 1 || !(dsi_->scfg[cpu][2] & (1u << 16))) {
        return;
    }
    for (unsigned index = 0; index < 4; ++index) {
        const auto control = dsi_->ndma[cpu][index].regs[6];
        if ((control & 0x80000000u) && ((control >> 24u) & 0x1Fu) == mode) {
            const auto& channel = dsi_->ndma[cpu][index];
            // A FIFO-to-FIFO transfer needs both endpoints ready. In
            // particular SD may still have a sector while AES is backpressured.
            if (cpu == 1) {
                if (channel.source == 0x0400490Cu && !dsi_->sdmmc.DmaRequest()) continue;
                if (channel.source == 0x04004B0Cu && !dsi_->sdio.DmaRequest()) continue;
                if (channel.destination == 0x04004B0Cu && !dsi_->sdio.DmaRequest()) continue;
                if (channel.source == 0x0400440Cu && !dsi_->aes.OutputRequest()) continue;
                if (channel.destination == 0x04004408u && !dsi_->aes.InputRequest()) continue;
            }
            RunNdma(cpu, index);
        }
    }
}

void Io::RunNdma(int cpu, unsigned index) {
    if (running_ndma_) {
        return;
    }
    running_ndma_ = true;
    auto& channel = dsi_->ndma[cpu][index];
    // Latch the programmed settings: a write into I/O may change the registers.
    const auto regs = channel.regs;
    const uint32_t control = regs[6];
    const bool immediate = (control & 0x10000000u) != 0;
    const bool infinite = !immediate && (control & 0x20000000u) != 0;
    uint32_t count = regs[3] ? regs[3] : 0x1000000u;
    if (!immediate && !infinite) {
        count = std::min(count, channel.remaining);
    }
    const uint32_t source_mode = (control >> 13u) & 3u;
    const uint32_t dest_mode = (control >> 10u) & 3u;
    const uint32_t source_step = source_mode == 0 ? 4u : source_mode == 1 ? uint32_t(-4) : 0u;
    const uint32_t dest_step = dest_mode == 0 ? 4u : dest_mode == 1 ? uint32_t(-4) : 0u;
    const uint32_t source = channel.source, dest = channel.destination;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t word = source_mode == 3 ? regs[5] : memory_.DmaRead(cpu == 0, channel.source, 4);
        memory_.DmaWrite(cpu == 0, channel.destination, word, 4);
        channel.source += source_step;
        channel.destination += dest_step;
    }
    ChargeDma(cpu, source, dest, count, true);
    if (control & (1u << 15)) {
        channel.source = regs[0];
    }
    if (control & (1u << 12)) {
        channel.destination = regs[1];
    }
    if (!immediate && !infinite) {
        channel.remaining -= count;
    }
    if (immediate || (!infinite && channel.remaining == 0)) {
        channel.regs[6] &= ~0x80000000u;
    }
    if ((control & (1u << 30)) && (!infinite ? !(channel.regs[6] & 0x80000000u) : true)) {
        cpus_[cpu].iflags |= 1u << (28u + index);
    }
    running_ndma_ = false;
    if (dsi_ && dsi_->service_again) ServiceDsi();
}

void Io::Reset(bool warm) {
    irq2_pending_ = 0;
    arm9_clock_shift_ = 1;
    running_ndma_ = false;
    if (memory_.model() == ConsoleModel::Dsi) {
        if (!dsi_) {
            dsi_ = std::make_unique<DsiIo>();
        }
        const auto power = dsi_->i2c;
        *dsi_ = {};
        if (warm) {
            dsi_->i2c = power;
            dsi_->i2c.Reset(true);
        }
        dsi_->sdmmc.AttachSd(memory_.dsi_sd());
        dsi_->sdmmc.Reset();
        dsi_->sdio.Reset();
        dsi_->wifi_sdio.Reset();
        const auto& fw = memory_.firmware_image();
        if (fw.size() >= 0x3Cu) {
            std::array<uint8_t, 6> mac{};
            std::copy_n(fw.begin() + 0x36, 6, mac.begin());
            dsi_->wifi_sdio.SetMacAddress(mac);
        }
        if (fw.size() >= 0x1FEu) {
            dsi_->wifi_sdio.SetBoardType(fw[0x1FDu]);
        }
        dsi_->sdio.AttachWifi(&dsi_->wifi_sdio);
        dsi_->sdmmc.AttachNand(memory_.dsi_nand());
        dsi_->sdmmc.AttachSd(memory_.dsi_sd());
        dsi_->scfg[0][1] = 0x84u;
        dsi_->scfg[1][1] = 0x180u;
        dsi_->scfg[0][2] = 0x8307F100u;
        dsi_->scfg[1][2] = 0x93FFFB06u;
        memory_.SetDsiRamMode(3u);
    }
    cpus_ = {};
    for (CpuIo& cpu : cpus_) {
        cpu.timers.Reset();
    }
    cpus_[1].powcnt = 0x0001u; // POWCNT2: speakers on at power-up
    ipc_.Reset();
    card_.Reset();
    card_polls_ = {};
    spi_.Reset();
    spi_.set_dsi_mode(dsi_ != nullptr);
    math_.Reset();
    rtc_.Reset();
    wifi_.Reset();
    sound_.Reset();
    dma_fill_ = {};
    exmem_shared_ = 0u;
    wifiwaitcnt_ = 0u;
    rcnt_ = 0u;
    held_keys_ = 0u;
    pumping_geometry_dma_ = false;
    pen_down_ = false;
    vcount_ = 0u;
    arm7_halt_requested_ = false;
    gba_mode_requested_ = false;
    sleeping_ = false;
    dma_cycles_ = {}; // the lid stays as the player left it
    timer_batches_ = {};
    time_ = 0u;
    math_busy_until_ = {};
}


void Io::CollectIpcIrqs() noexcept {
    for (int cpu = 0; cpu < 2; ++cpu) {
        cpus_[cpu].iflags |= ipc_.TakeIrqs(cpu);
    }
}


bool Io::ReadWord(int cpu, uint32_t address, uint32_t mask, uint32_t& value) {
    CpuIo& self = cpus_[cpu];
    value = 0u;
    if (dsi_ && ReadDsiWord(cpu, address, mask, value)) {
        return true;
    }
    if (address >= kDmaFirst && address <= kDmaLast) {
        const DmaChannel& channel = self.dma[(address - kDmaFirst) / 12u];
        const uint32_t field = (address - kDmaFirst) % 12u;
        value = field == 0u ? channel.source : field == 4u ? channel.destination : channel.control;
        return true;
    }
    if (cpu == 0 && address >= kDmaFillFirst && address <= kDmaFillLast) {
        value = dma_fill_[(address - kDmaFillFirst) / 4u];
        return true;
    }
    if (address >= kTimerFirst && address <= kTimerLast) {
        SyncTimers(cpu);
        value = self.timers.ReadWord(address - kTimerFirst);
        return true;
    }
    if (cpu == 0 && address != kDispStat && EngineRegister(address)) {
        value = memory_.engine(address >= kEngineB ? 1 : 0).ReadWord(address & 0xFFFu);
        return true;
    }
    if (address >= kCardFirst && address <= kCardLast) {
        SyncCard(cpu);
        value = cpu == CardOwner() ? card_.ReadWord(address - kCardFirst, Now(cpu)) : 0u; // EXMEMCNT gives the slot to one CPU
        if (address == kRomCtrl) {
            SkipCardPolls(cpu, value);
        }
        return true;
    }
    if (address == kCardData) {
        if (cpu == CardOwner()) {
            SyncCard(cpu);
            value = card_.ReadData(Now(cpu));
            RaiseCardIrq();
        }
        return true;
    }
    if (address == kSpi && cpu == 1) {
        value = spi_.ReadWord(Now(cpu));
        return true;
    }
    if (cpu == 0 && address >= kMathFirst && address <= kMathLast) {
        const uint32_t offset = address - kMathFirst;
        value = math_.ReadWord(offset);
        if ((offset == 0u || offset == MathUnit::kSquareRootFirst) && Now(cpu) < math_busy_until_[offset == 0u ? 0 : 1]) {
            value |= 0x8000u;
        }
        return true;
    }
    if (cpu == 1 && address >= kWifiFirst && address <= kWifiLast) {
        value = wifi_.ReadWord(address - kWifiFirst);
        if (wifi_.ConsumeIrq()) {
            cpus_[1].iflags |= Wifi::kIrq;
        }
        return true;
    }
    if (cpu == 0 && address >= Gpu3d::kRegistersFirst && address <= Gpu3d::kRegistersLast) {
        value = memory_.gpu3d().ReadWord(address);
        return true;
    }
    if (cpu == 1 && address >= kSoundFirst && address <= kSoundLast) {
        value = sound_.ReadWord(address - kSoundFirst);
        return true;
    }
    switch (address) {
    case kDispStat:
        // GBATEK: DSi DISPSTAT bit6 is read-only LCD initialization ready.
        // Our LCD has no asynchronous power-up delay; it is ready at reset.
        value = self.dispstat | (dsi_ ? 0x40u : 0u) | (static_cast<uint32_t>(vcount_) << 16u);
        return true;
    case kKeyInput:
        value = (kKeysReleased & ~held_keys_) | (static_cast<uint32_t>(self.keycnt) << 16u); // 0 = pressed
        return true;
    case kRcntExtKey:
        if (cpu != 1) {
            return false;
        }
        value = rcnt_ | (static_cast<uint32_t>(ExtKeys()) << 16u);
        if (rtc_.interrupt_low()) {
            value &= ~kRcntSi; // the clock pulls it down, whatever else is there
        } else if ((rcnt_ & kRcntSiOutput) == 0u) {
            value |= kRcntSi;
        }
        return true;
    case kRtc:
        value = rtc_.Read();
        return cpu == 1;
    case kIpcSync:
        value = ipc_.ReadSync(cpu);
        return true;
    case kIpcFifoCnt:
        value = ipc_.ReadFifoControl(cpu);
        return true;
    case kIpcFifoSend:
        return true; // Write-only
    case kIpcFifoRecv:
        value = ipc_.Receive(cpu);
        CollectIpcIrqs();
        return true;
    case kExmem:
        value = (cpu == 0 ? 0u : static_cast<uint32_t>(wifiwaitcnt_) << 16u) |
            self.exmem_local | exmem_shared_ | (1u << 13);
        return true;
    case kIme:
        value = self.ime;
        return true;
    case kIe:
        value = self.ie;
        return true;
    case kIf:
        value = self.iflags;
        return true;
    case kVramCntAD:
        value = cpu == 0 ? 0u : memory_.video().vramstat() | (static_cast<uint32_t>(memory_.wramcnt()) << 8u); // VRAMCNT is write-only
        return true;
    case kVramCntEG:
        if (cpu != 0) {
            return false;
        }
        value = static_cast<uint32_t>(memory_.wramcnt()) << 24u;
        return true;
    case kVramCntHI:
        return cpu == 0;
    case kPostFlg:
        value = self.postflg;
        return true;
    case kPowCnt:
        value = self.powcnt;
        return true;
    default:
        return false;
    }
}


bool Io::WriteWord(int cpu, uint32_t address, uint32_t value, uint32_t mask) {
    CpuIo& self = cpus_[cpu];
    if (dsi_ && WriteDsiWord(cpu, address, value, mask)) {
        return true;
    }
    if (address >= kDmaFirst && address <= kDmaLast) {
        WriteDma(cpu, (address - kDmaFirst) / 12u, (address - kDmaFirst) % 12u, value, mask);
        return true;
    }
    if (cpu == 0 && address >= kDmaFillFirst && address <= kDmaFillLast) {
        uint32_t& fill = dma_fill_[(address - kDmaFillFirst) / 4u];
        fill = Merge(fill, value, mask);
        return true;
    }
    if (address >= kTimerFirst && address <= kTimerLast) {
        SyncTimers(cpu);
        self.timers.WriteWord(address - kTimerFirst, value, mask);
        timer_batches_[cpu].until_overflow = 0u; // recomputed after the next slice
        return true;
    }
    if (cpu == 0 && address != kDispStat && EngineRegister(address)) {
        memory_.engine(address >= kEngineB ? 1 : 0).WriteWord(address & 0xFFFu, value, mask);
        return true;
    }
    if (address >= kCardFirst && address <= kCardLast) {
        if (cpu != CardOwner()) {
            return true; // The other CPU has the slot.
        }
        SyncCard(cpu);
        card_.WriteWord(address - kCardFirst, value, mask, Now(cpu));
        return true;
    }
    if (address == kSpi && cpu == 1) {
        spi_.WriteWord(value, mask, Now(cpu), memory_.firmware_image());
        return true;
    }
    if (cpu == 0 && address >= kMathFirst && address <= kMathLast) {
        const uint32_t offset = address - kMathFirst;
        math_.WriteWord(offset, value, mask);
        math_busy_until_[offset < MathUnit::kSquareRootFirst ? 0 : 1] = Now(cpu) + math_.Duration(offset);
        return true;
    }
    if (cpu == 1 && address >= kWifiFirst && address <= kWifiLast) {
        wifi_.WriteWord(address - kWifiFirst, value, mask);
        if (wifi_.ConsumeIrq()) {
            cpus_[1].iflags |= Wifi::kIrq;
        }
        return true;
    }
    if (cpu == 0 && address >= Gpu3d::kRegistersFirst && address <= Gpu3d::kRegistersLast) {
        memory_.gpu3d().WriteWord(address, value, mask);
        PumpGeometryDma();
        AssertGeometryIrq();
        return true;
    }
    if (cpu == 1 && address >= kSoundFirst && address <= kSoundLast) {
        sound_.WriteWord(address - kSoundFirst, value, mask);
        return true;
    }
    switch (address) {
    case kDispStat:
        self.dispstat = static_cast<uint16_t>(Merge(self.dispstat, value, mask & kDispStatWritable));
        UpdateVCountMatch(cpu);
        return true; // VCOUNT writes (for linked consoles) are ignored.
    case kKeyInput: {
        const bool before = KeyCombinationHeld(cpu);
        self.keycnt = static_cast<uint16_t>(Merge(self.keycnt, value >> 16u, (mask >> 16u) & 0xC3FFu));
        self.iflags |= !before && KeyCombinationHeld(cpu) ? kIrqKeypad : 0u;
        return true;
    }
    case kRcntExtKey:
        if (cpu != 1) {
            return false;
        }
        rcnt_ = static_cast<uint16_t>(Merge(rcnt_, value, mask & 0xFFFFu));
        return true; // EXTKEYIN is read-only.
    case kRtc:
        if (cpu != 1) {
            return false;
        }
        if ((mask & 0xFFFFu) != 0u) {
            rtc_.Write(static_cast<uint16_t>(value), static_cast<uint16_t>(mask));
            CollectClockIrq();
        }
        return true;
    case kIpcSync:
        ipc_.WriteSync(cpu, value, mask);
        CollectIpcIrqs();
        return true;
    case kIpcFifoCnt:
        ipc_.WriteFifoControl(cpu, value, mask);
        CollectIpcIrqs();
        return true;
    case kIpcFifoSend:
        ipc_.Send(cpu, value);
        CollectIpcIrqs();
        return true;
    case kExmem:
        self.exmem_local = static_cast<uint16_t>(Merge(self.exmem_local, value, mask & 0x007Fu));
        if (cpu == 0) {
            exmem_shared_ = static_cast<uint16_t>(Merge(exmem_shared_, value, mask & 0xC880u));
        } else {
            wifiwaitcnt_ = static_cast<uint16_t>(Merge(wifiwaitcnt_, value >> 16u, (mask >> 16u) & 0x003Fu));
        }
        return true;
    case kIme:
        self.ime = Merge(self.ime, value, mask & 1u);
        return true;
    case kIe:
        self.ie = Merge(self.ie, value, mask);
        return true;
    case kIf:
        self.iflags &= ~(value & mask); // Write 1 to acknowledge
        AssertGeometryIrq();
        return true;
    case kVramCntAD:
    case kVramCntEG:
    case kVramCntHI:
        if (cpu != 0) {
            return address == kVramCntAD && (mask & 0xFFFFu) == 0u; // ARM7 VRAMSTAT/WRAMSTAT are read-only
        }
        for (uint32_t lane = 0u; lane < 4u; ++lane) {
            if ((mask & (0xFFu << (lane * 8u))) == 0u) {
                continue;
            }
            const uint8_t byte = static_cast<uint8_t>(value >> (lane * 8u));
            const uint32_t index = (address - kVramCntAD) + lane;
            if (index == 7u) {
                memory_.set_wramcnt(byte); // 4000247h WRAMCNT
            } else if (index < 10u) {
                memory_.video().SetBankControl(index < 7u ? index : index - 1u, byte); // 4000248h-249h are H and I
            }
        }
        return true;
    case kPostFlg:
        if ((mask & 0xFFu) != 0u) {
            // Bit 0 cannot be cleared once set; bit 1 is plain R/W on the ARM9 only.
            self.postflg = static_cast<uint8_t>((self.postflg & 1u) | (value & (cpu == 0 ? 3u : 1u)));
        }
        if (cpu == 1 && (mask & 0xFF00u) != 0u) {
            switch ((value >> 14u) & 3u) { // HALTCNT bits 6-7
            case 1u: gba_mode_requested_ = true; break;
            case 2u: arm7_halt_requested_ = true; break;
            case 3u: arm7_halt_requested_ = sleeping_ = true; break;
            default: break;
            }
        }
        return true;
    case kPowCnt:
        self.powcnt = static_cast<uint16_t>(Merge(self.powcnt, value, mask & (cpu == 0 ? 0x820Fu : 0x0003u)));
        return true;
    default:
        return false;
    }
}


void Io::FlushTimers(int cpu) noexcept {
    TimerBatch& batch = timer_batches_[cpu];
    cpus_[cpu].iflags |= cpus_[cpu].timers.Advance(batch.pending);
    batch = {0u, cpus_[cpu].timers.CyclesUntilOverflow()};
}


// How far `cpu` is into its slice, in ARM7 cycles.
uint32_t Io::SlicePosition(int cpu) const noexcept {
    const SliceClock& clock = slice_clocks_[cpu];
    if (clock.balance == nullptr) {
        return 0u;
    }
    const int64_t position = std::clamp<int64_t>(static_cast<int64_t>(clock.cycles) - *clock.balance, 0, clock.cycles);
    return static_cast<uint32_t>(position) >> clock.shift;
}


void Io::SyncTimers(int cpu) noexcept {
    SliceClock& clock = slice_clocks_[cpu];
    const uint32_t now = SlicePosition(cpu);
    if (now > clock.timers_done) {
        timer_batches_[cpu].pending += now - clock.timers_done;
        clock.timers_done = now;
    }
    FlushTimers(cpu);
}


void Io::AdvanceTimers(uint32_t cycles, bool cpus_idle) {
    for (int cpu = 0; cpu < 2; ++cpu) {
        timer_batches_[cpu].pending += cycles - slice_clocks_[cpu].timers_done;
        slice_clocks_[cpu].timers_done = 0u;
        if (timer_batches_[cpu].pending >= timer_batches_[cpu].until_overflow) {
            FlushTimers(cpu);
        }
    }
    // Several words may have come since the last slice. Each moves at its own time, so the next one is not late.
    const uint64_t end = time_ + cycles;
    while (card_.event_at() <= end) {
        time_ = card_.event_at();
        if (cpus_idle) {
            dma_cycles_ = {}; // nobody was held up by the word before
        }
        card_.Advance(time_);
        PumpCardDma();
    }
    time_ = end;
    if (spi_.ConsumeIrq(time_)) {
        cpus_[1].iflags |= Spi::kIrq;
    }
    if (rtc_.running()) {
        AdvanceClock(cycles);
    }
    wifi_.Advance(cycles);
    if (wifi_.ConsumeIrq()) {
        cpus_[1].iflags |= Wifi::kIrq;
    }
    if (dsi_ && dsi_->wifi_sdio.Advance(cycles)) {
        ServiceDsi();
    }
}


// GBATEK "DS Real-Time Clock", Interrupt: in general-purpose mode, with RCNT bit 8, when SI falls.
void Io::CollectClockIrq() noexcept {
    if (rtc_.ConsumeFallingEdge() && (rcnt_ & 0xC100u) == 0x8100u) {
        cpus_[1].iflags |= kIrqSerial;
    }
}


void Io::AdvanceGeometry(uint32_t cycles) {
    memory_.gpu3d().Advance(cycles);
    PumpGeometryDma();
    AssertGeometryIrq();
}


// KEYCNT: bit 14 enables the IRQ; bit 15 asks for all selected buttons instead of any.
bool Io::KeyCombinationHeld(int cpu) const noexcept {
    const uint32_t keycnt = cpus_[cpu].keycnt;
    const uint32_t selected = keycnt & 0x3FFu;
    const uint32_t pressed = held_keys_ & selected;
    return (keycnt & 0x4000u) != 0u && pressed != 0u && ((keycnt & 0x8000u) == 0u || pressed == selected);
}


// The time a DMA burst holds the bus, from GBATEK's data access table without the ARM9's own penalty.
// shortcut: the CPU waits for all of it, though one running from TCM or cache could carry on; and the
// data moves at once, so the other CPU can see the end of a long transfer early.
void Io::ChargeDma(int cpu, uint32_t source, uint32_t destination, uint32_t units, bool wide) noexcept {
    const arm::AccessTimes& times = *memory_.arm7().access_times();
    const bool both_main = (source >> 24u) == 2u && (destination >> 24u) == 2u; // never sequential
    uint32_t cycles = 0u;
    for (const uint32_t address : {source, destination}) {
        const auto& cost = times.cost[(address >> 24u) & 0xFu][0];
        cycles += cost[0][wide ? 1 : 0] + (units - 1u) * cost[both_main ? 0 : 1][wide ? 1 : 0];
    }
    dma_cycles_[cpu] += cpu == 0 ? cycles * Arm9ClockScale() : cycles;
}


void Io::UpdateVCountMatch(int cpu) noexcept {
    CpuIo& self = cpus_[cpu];
    const uint16_t lyc = static_cast<uint16_t>((self.dispstat >> 8u) | ((self.dispstat & 0x0080u) << 1u));
    const bool match = vcount_ == lyc;
    if (match && (self.dispstat & kIrqVCount) == 0u && (self.dispstat & 0x0020u) != 0u) {
        self.iflags |= kIrqVCount;
    }
    self.dispstat = static_cast<uint16_t>((self.dispstat & ~kIrqVCount) | (match ? kIrqVCount : 0u));
}


void Io::StartLine(uint16_t vcount) {
    vcount_ = vcount;
    if (vcount == 0u) {
        memory_.gpu3d().FinishRender(); // the 3D picture rendered from line 214 is shown from line 0
    }
    memory_.engine(0).StartLine(vcount);
    memory_.engine(1).StartLine(vcount);
    const bool vblank = vcount >= kVisibleLines && vcount < kTotalLines - 1u; // Flag clears on the last line.
    for (int cpu = 0; cpu < 2; ++cpu) {
        CpuIo& self = cpus_[cpu];
        self.dispstat = static_cast<uint16_t>((self.dispstat & ~0x0003u) | (vblank ? 0x0001u : 0u));
        UpdateVCountMatch(cpu); // Before V-Blank DMA, which may read DISPSTAT.
        if (vcount == kVisibleLines) {
            if ((self.dispstat & 0x0008u) != 0u) {
                self.iflags |= kIrqVBlank;
            }
            TriggerDma(cpu, 1u); // V-Blank DMA on both CPUs
        }
    }
    // Start mode 3. GBATEK only says "synchronize to start of display". The GBA's mode in its place, video capture, moves
    // one line at a time from line 2 on and turns itself off two lines after the last: taken to be the same here.
    if (vcount >= 2u && vcount < kVisibleLines + 2u) {
        TriggerDma(0, kDmaStartOfDisplay);
    } else if (vcount == kVisibleLines + 2u) {
        for (DmaChannel& channel : cpus_[0].dma) {
            if (DmaStartMode(0, channel.control) == kDmaStartOfDisplay) {
                channel.control &= ~kDmaEnable;
            }
        }
    }
    if (vcount < kVisibleLines) {
        // Main memory display DMA (ARM9 start mode 4) starts at the frame after it is enabled and
        // feeds DISP_MMEM_FIFO 4 words (8 pixels) at a time: one line is 32 bursts.
        for (uint32_t index = 0u; index < 4u; ++index) {
            DmaChannel& channel = cpus_[0].dma[index];
            const bool display_dma = (channel.control & kDmaEnable) != 0u && DmaStartMode(0, channel.control) == 4u;
            display_dma_started_[index] = display_dma && (display_dma_started_[index] || vcount == 0u);
            for (uint32_t burst = 0u; burst < 32u && display_dma_started_[index]; ++burst) {
                RunDma(0, index);
                display_dma_started_[index] = (channel.control & kDmaEnable) != 0u;
            }
        }
    }
    Gpu3d& gpu3d = memory_.gpu3d();
    if (vcount == kVisibleLines) {
        gpu3d.StartVBlank((cpus_[0].powcnt & 0x8000u) == 0u); // a pending SWAP_BUFFERS takes effect
        PumpGeometryDma();
        AssertGeometryIrq();
    } else if (vcount == kRenderStartLine) {
        gpu3d.RenderFrame(memory_.engine(0).disp3dcnt()); // the renderer starts 48 lines before the display
    }
}


void Io::StartHBlank() {
    for (int cpu = 0; cpu < 2; ++cpu) {
        CpuIo& self = cpus_[cpu];
        self.dispstat |= 0x0002u;
        if ((self.dispstat & 0x0010u) != 0u) {
            self.iflags |= kIrqHBlank;
        }
    }
    if (vcount_ < kVisibleLines) {
        TriggerDma(0, 2u); // ARM9 H-Blank DMA, paused during V-Blank
    }
}


uint32_t Io::DmaStartMode(int cpu, uint32_t control) noexcept {
    return cpu == 0 ? (control >> 27u) & 7u : (control >> 28u) & 3u;
}


void Io::WriteDma(int cpu, uint32_t channel_index, uint32_t field, uint32_t value, uint32_t mask) {
    DmaChannel& channel = cpus_[cpu].dma[channel_index];
    if (field == 0u) {
        channel.source = Merge(channel.source, value, mask);
        return;
    }
    if (field == 4u) {
        channel.destination = Merge(channel.destination, value, mask);
        return;
    }
    SyncCard(cpu);
    const bool was_enabled = (channel.control & kDmaEnable) != 0u;
    channel.control = Merge(channel.control, value, mask);
    if (was_enabled || (channel.control & kDmaEnable) == 0u) {
        return;
    }
    // Enabling latches SAD, DAD, and the word count into internal counters.
    const uint32_t count_bits = cpu == 0 ? 0x1FFFFFu : channel_index == 3u ? 0xFFFFu : 0x3FFFu;
    channel.internal_source = channel.source;
    channel.internal_destination = channel.destination;
    channel.internal_count = channel.control & count_bits;
    if (cpu == 0) {
        display_dma_started_[channel_index] = false; // main memory display DMA waits for the next frame
    }
    if (DmaStartMode(cpu, channel.control) == 0u) {
        RunDma(cpu, channel_index);
    } else if (cpu == 0 && DmaStartMode(cpu, channel.control) == 7u) {
        PumpGeometryDma();
    } else if (cpu == CardOwner() && DmaStartMode(cpu, channel.control) == (cpu == 0 ? 5u : 2u)) {
        PumpCardDma(); // Card data may already be waiting.
    }
}


void Io::RunDma(int cpu, uint32_t channel_index) {
    DmaChannel& channel = cpus_[cpu].dma[channel_index];
    const uint32_t control = channel.control;
    const uint32_t unit = (control & (1u << 26)) != 0u ? 4u : 2u;
    const uint32_t count_bits = cpu == 0 ? 0x1FFFFFu : channel_index == 3u ? 0xFFFFu : 0x3FFFu;
    uint32_t units = channel.internal_count;
    if (units == 0u) {
        units = count_bits + 1u; // Zero means the maximum length.
    }
    const auto step = [unit](uint32_t mode) -> int32_t {
        return mode == 1u ? -static_cast<int32_t>(unit) : mode == 2u ? 0 : static_cast<int32_t>(unit);
    };
    const uint32_t destination_mode = (control >> 21u) & 3u;
    const int32_t destination_step = step(destination_mode);
    const int32_t source_step = step((control >> 23u) & 3u);
    const bool arm9 = cpu == 0;
    ChargeDma(cpu, channel.internal_source, channel.internal_destination, units, unit == 4u);
    for (uint32_t i = 0u; i < units; ++i) {
        const uint32_t data = memory_.DmaRead(arm9, channel.internal_source & ~(unit - 1u), unit);
        memory_.DmaWrite(arm9, channel.internal_destination & ~(unit - 1u), data, unit);
        channel.internal_source += static_cast<uint32_t>(source_step);
        channel.internal_destination += static_cast<uint32_t>(destination_step);
    }
    if ((control & (1u << 30)) != 0u) {
        cpus_[cpu].iflags |= 1u << (8u + channel_index);
    }
    const bool repeat = (control & (1u << 25)) != 0u && DmaStartMode(cpu, control) != 0u;
    if (repeat) {
        channel.internal_count = control & count_bits;
        if (destination_mode == 3u) {
            channel.internal_destination = channel.destination;
        }
    } else {
        channel.control &= ~kDmaEnable;
    }
}


const Io::DmaChannel* Io::CardDma() const noexcept {
    const int owner = CardOwner();
    const auto& channels = cpus_[owner].dma;
    const auto found = std::find_if(channels.begin(), channels.end(), [owner](const DmaChannel& channel) {
        return (channel.control & kDmaEnable) != 0u && DmaStartMode(owner, channel.control) == (owner == 0 ? 5u : 2u);
    });
    return found != channels.end() ? &*found : nullptr;
}


void Io::SyncCard(int cpu) noexcept {
    if (cpu == CardOwner() && Now(cpu) >= card_.event_at() && CardDma() == nullptr) { // a DMA takes its words at the end of the slice
        card_.Advance(Now(cpu));
        RaiseCardIrq();
    }
}


// Programs wait for each word in a small loop, for a good part of a loading screen. When the last two rounds took equally long
// and the next one is sure to be the same, this read takes as long as all those that cannot see a change either.
void Io::SkipCardPolls(int cpu, uint32_t romctrl) noexcept {
    const SliceClock& clock = slice_clocks_[cpu];
    if ((romctrl & (GameCard::kBusy | GameCard::kDataReady)) != GameCard::kBusy || clock.balance == nullptr) {
        return;
    }
    const uint32_t shift = clock.shift;
    const int64_t now = static_cast<int64_t>(time_ << shift) + clock.cycles - *clock.balance;
    const uint32_t pc = attached_cpus_[cpu]->state().r[15];
    CardPoll& poll = card_polls_[cpu];
    const uint64_t period = pc == poll.pc ? static_cast<uint64_t>(now) - poll.at : 0u;
    const bool steady = period != 0u && period == poll.period && period < 0x100u;
    const bool checked = steady && poll.checked; // it has been in the loop since
    poll = {pc, static_cast<uint64_t>(now), period, checked ? poll.loop_bytes : 0u, steady};
    if (steady && !checked) {
        poll.loop_bytes = LoopBytes(attached_cpus_[cpu]->state(), cpu == 0 ? memory_.arm9() : memory_.arm7(), romctrl);
    }
    if (poll.loop_bytes == 0u) {
        return;
    }
    const int64_t change = static_cast<int64_t>(card_.event_at() << shift);
    const int64_t rounds = (std::min(change - now, *clock.balance) - 1) / static_cast<int64_t>(period);
    if (rounds > 0) {
        poll.at += static_cast<uint64_t>(rounds) * period;
        attached_cpus_[cpu]->Stall(static_cast<uint32_t>(rounds * static_cast<int64_t>(period)));
    }
}


// Until when nobody but a program that asks can tell that words arrive: with a DMA for each, the last one ends the block.
uint64_t Io::CardDeadline() const noexcept {
    const DmaChannel* dma = CardDma();
    if (dma == nullptr) {
        return card_.words_remaining() == 0u ? card_.event_at() : GameCard::kNever;
    }
    constexpr uint32_t kRepeat = 1u << 25;
    constexpr uint32_t kIrq = 1u << 30;
    return (dma->control & (kRepeat | kIrq)) == kRepeat && dma->internal_count == 1u ? card_.last_word_at() : card_.event_at();
}


void Io::PumpCardDma() {
    // One DMA run per ready card word; the DMA itself reads 4100010h, so this loops instead of recursing.
    const int owner = CardOwner();
    while (card_.data_ready()) {
        const uint32_t words_before = card_.words_remaining();
        const DmaChannel* dma = CardDma();
        if (dma != nullptr) {
            RunDma(owner, static_cast<uint32_t>(dma - cpus_[owner].dma.data()));
        }
        if (dma == nullptr || card_.words_remaining() == words_before) {
            break; // No card DMA (the CPU reads the port itself), or one that does not read 4100010h.
        }
    }
    RaiseCardIrq();
}


void Io::AssertGeometryIrq() noexcept {
    // The geometry FIFO IRQ is level-triggered: it stays set while its condition holds.
    const Gpu3d& gpu3d = memory_.gpu3d();
    const uint32_t mode = gpu3d.irq_mode();
    if ((mode == 1u && gpu3d.fifo_less_than_half()) || (mode == 2u && gpu3d.fifo_empty())) {
        cpus_[0].iflags |= kGxFifoIrq;
    }
}


void Io::PumpGeometryDma() {
    if (pumping_geometry_dma_) {
        return;
    }
    pumping_geometry_dma_ = true;
    Gpu3d& gpu3d = memory_.gpu3d();
    for (uint32_t index = 0u; index < 4u; ++index) {
        DmaChannel& channel = cpus_[0].dma[index];
        while ((channel.control & kDmaEnable) != 0u && DmaStartMode(0, channel.control) == 7u && gpu3d.fifo_less_than_half()) {
            uint32_t remaining = channel.internal_count == 0u ? 0x200000u : channel.internal_count; // zero means the maximum
            const uint32_t burst = std::min(remaining, 112u);
            const uint32_t source_mode = (channel.control >> 23u) & 3u;
            const int32_t source_step = source_mode == 1u ? -4 : source_mode == 2u ? 0 : 4;
            ChargeDma(0, channel.internal_source, channel.internal_destination, burst, true);
            for (uint32_t i = 0u; i < burst; ++i) {
                const uint32_t data = memory_.DmaRead(true, channel.internal_source & ~3u, 4u);
                memory_.DmaWrite(true, channel.internal_destination & ~3u, data, 4u); // GXFIFO, fixed
                channel.internal_source += static_cast<uint32_t>(source_step);
            }
            remaining -= burst;
            channel.internal_count = remaining;
            if (remaining == 0u) {
                if ((channel.control & (1u << 30)) != 0u) {
                    cpus_[0].iflags |= 1u << (8u + index);
                }
                channel.control &= ~kDmaEnable;
            }
        }
    }
    pumping_geometry_dma_ = false;
}


uint16_t Io::ExtKeys() const noexcept {
    uint16_t keys = kExtKeysReleased & ~static_cast<uint16_t>((held_keys_ >> 10u) & 3u); // X, Y
    keys |= lid_closed_ ? kExtLidClosed : 0u;
    return pen_down_ ? static_cast<uint16_t>(keys & ~kExtPenUp) : keys;
}


void Io::RaiseCardIrq() noexcept {
    if (card_.ConsumeTransferIrq()) {
        cpus_[CardOwner()].iflags |= GameCard::kTransferIrq;
    }
}


void Io::TriggerDma(int cpu, uint32_t mode) {
    for (uint32_t channel = 0u; channel < 4u; ++channel) {
        const uint32_t control = cpus_[cpu].dma[channel].control;
        if ((control & kDmaEnable) != 0u && DmaStartMode(cpu, control) == mode) {
            RunDma(cpu, channel);
        }
    }
}


void Io::SyncState(core::StateStream& s) {
    FlushTimers(0);
    FlushTimers(1);
    s.Tag("DSIO");
    s.Value(cpus_);
    for (CpuIo& cpu : cpus_) { // before version 10 it held whatever was there
        cpu.padding = 0u;
        cpu.padding_middle = 0u;
        cpu.timers.ClearPadding();
    }
    ipc_.SyncState(s);
    card_.SyncState(s, time_);
    card_polls_ = {};
    spi_.SyncState(s, time_);
    s.Value(math_);
    math_.ClearPadding();
    rtc_.SyncState(s);
    wifi_.SyncState(s);
    sound_.SyncState(s);
    s.Value(dma_fill_);
    s.Value(exmem_shared_);
    s.Value(wifiwaitcnt_);
    s.Value(rcnt_);
    s.Value(held_keys_);
    s.Value(pen_down_);
    s.Value(vcount_);
    s.Value(arm7_halt_requested_);
    s.Value(gba_mode_requested_);
    s.Value(display_dma_started_);
    if (s.version() >= 7u) {
        s.Value(sleeping_);
        s.Value(dma_cycles_);
        bool closed = lid_closed_;
        s.Value(closed);
        if (s.loading()) { // the lid stays where the player has it: a game saved asleep wakes when it is open
            cpus_[1].iflags |= closed && !lid_closed_ ? kIrqHinge : 0u;
        }
    } else {
        sleeping_ = false;
        dma_cycles_ = {};
    }
    if (s.version() >= 13u) {
        s.Time(math_busy_until_[0], time_);
        s.Time(math_busy_until_[1], time_);
    } else if (s.loading()) {
        math_busy_until_ = {};
    }
    if (dsi_) {
        s.Tag("TWLI");
        s.Value(dsi_->scfg);
        s.Value(dsi_->ndmagcnt);
        s.Value(dsi_->ndma);
        s.Value(dsi_->ie2);
        s.Value(dsi_->if2);
        s.Value(dsi_->boot_sectors);
        s.Value(dsi_->gpio);
        s.Value(dsi_->gpio_wifi);
        s.Value(dsi_->sound_ext);
        s.Value(dsi_->mic);
        s.Value(dsi_->camera);
        s.Value(dsi_->dsp);
        dsi_->aes.SyncState(s);
        dsi_->i2c.SyncState(s);
        dsi_->sdmmc.SyncState(s);
        dsi_->sdio.SyncState(s);
        if (s.version() >= core::StateStream::kDsiWifiVersion) {
            dsi_->wifi_sdio.SyncState(s);
        } else if (s.loading()) {
            dsi_->wifi_sdio.Reset();
        }
        if (s.version() >= core::StateStream::kDsiCameraVersion) {
            dsi_->cam.SyncState(s);
        } else if (s.loading()) {
            dsi_->cam = {};
        }
        spi_.SyncDsiState(s);
        if (s.loading()) {
            dsi_->sdmmc.AttachNand(memory_.dsi_nand());
            dsi_->sdmmc.AttachSd(memory_.dsi_sd());
            dsi_->sdio.AttachWifi(&dsi_->wifi_sdio);
        }
        if (s.loading()) {
            irq2_pending_ = dsi_->ie2 & dsi_->if2;
            arm9_clock_shift_ = (dsi_->scfg[0][1] & 1u) ? 2u : 1u;
        }
    }
    if (s.loading()) {
        timer_batches_ = {};
    }
}

} // namespace emugbds::inds
