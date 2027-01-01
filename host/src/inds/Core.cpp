#include "emugbds/inds/Core.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/inds/HleBios.h"
#include "emugbds/inds/DsiNandFs.h"
#include "emugbds/inds/DsiWarmboot.h"

#include "emugbds/core/SaveFile.h"

#include "emugbds/arm/CpuConstants.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <utility>

namespace emugbds::inds {
namespace {

constexpr uint64_t kFirmwareSlot2TransitionFrames = 2u;
// One frame is 263 lines x 355 dots x 6 cycles of the 33.51 MHz ARM7 clock;
// the ARM9 runs at twice that rate.
constexpr uint32_t kArm7CyclesPerFrame = 560190u;
constexpr uint32_t kCyclesPerLine = 2130u;   // 355 dots x 6
// The flag, IRQ and DMA come 70 cycles after the 256 visible dots (1613 on the ARM7, in the same slice): GBATEK "DISPSTAT/VCOUNT".
constexpr uint32_t kHBlankStartCycle = 1606u;
constexpr uint32_t kSliceCycles = 32u;
constexpr uint32_t kIrqVectorOffset = 0x18u;

constexpr uint32_t kHeaderCopyAddress = 0x027FFE00u;
constexpr uint32_t kHeaderCopySize = 0x170u;
constexpr uint32_t kSecureAreaOffset = 0x4000u;
constexpr uint32_t kDestroyedSecureAreaId = 0xE7FFDEFFu;
constexpr uint32_t kBootDtcmBase = 0x027C0000u; // Above the 32 MiB ITCM window, below the header copy.

// Offset of the current firmware user settings (the copy with the newer 7-bit update
// counter, among the two at the end of the image), or 0 when the image is too small.
size_t CurrentUserSettings(const std::vector<uint8_t>& firmware) {
    if (firmware.size() < 0x20000u) {
        return 0u;
    }
    const size_t first = firmware.size() - 0x200u;
    const uint32_t count0 = firmware[first + 0x70u] | (firmware[first + 0x71u] << 8u);
    const uint32_t count1 = firmware[first + 0x170u] | (firmware[first + 0x171u] << 8u);
    return first + (((count1 - count0) & 0x7Fu) == 1u ? 0x100u : 0u);
}

constexpr uint32_t kCpsrSvc = 0xD3u; // IRQ/FIQ disabled, ARM state
constexpr uint32_t kCpsrIrq = 0xD2u;
constexpr uint32_t kCpsrSys = 0xDFu;

struct BootStacks {
    uint32_t svc;
    uint32_t irq;
    uint32_t sys;
};

// Enters `entry` in System mode with the banked stacks the firmware leaves behind.
void StartCpu(arm::ArmCpu& cpu, uint32_t entry, const BootStacks& stacks) {
    cpu.WriteCpsr(kCpsrSvc);
    cpu.state().r[13] = stacks.svc;
    cpu.WriteCpsr(kCpsrIrq);
    cpu.state().r[13] = stacks.irq;
    cpu.WriteCpsr(kCpsrSys);
    cpu.state().r[13] = stacks.sys;
    cpu.state().r[15] = entry & ~3u;
}

} // namespace

bool Core::CpuHost::OnSoftwareInterrupt(uint8_t swi_imm, uint32_t next_pc, bool from_thumb, std::string& error) {
    arm::ArmCpu& cpu = arm9_ ? core_.arm9_ : core_.arm7_;
    if (arm9_ && !from_thumb && swi_imm >= 0xF0u && swi_imm <= 0xF5u &&
        core_.bus_.HandleDldiSwi(next_pc - 4u, cpu.state().r)) {
        cpu.state().r[15] = next_pc;
        return true;
    }
    if (arm9_ ? !core_.bus_.HasBios9() : !core_.bus_.HasBios7()) {
        return HleBios::HandleSwi(arm9_, cpu, core_.bus_, swi_imm, next_pc, from_thumb, error);
    }
    // A Thumb SWI leaves LR at the next instruction; the BIOS reads the SWI number from [LR-2].
    const uint32_t vector_base = arm9_ ? core_.bus_.cp15().exception_base() : 0u;
    cpu.EnterException(arm::kCpuModeSupervisor, vector_base + arm::kSwiVectorAddress, false, next_pc, true);
    return true;
}


bool Core::CpuHost::OnCoprocessorRead(uint32_t coprocessor, uint32_t opcode1, uint32_t crn, uint32_t crm,
                                      uint32_t opcode2, uint32_t& value) {
    return arm9_ && coprocessor == 15u && core_.bus_.cp15().Read(opcode1, crn, crm, opcode2, value);
}


bool Core::CpuHost::OnCoprocessorWrite(uint32_t coprocessor, uint32_t opcode1, uint32_t crn, uint32_t crm,
                                       uint32_t opcode2, uint32_t value) {
    if (!arm9_ || coprocessor != 15u || !core_.bus_.cp15().Write(opcode1, crn, crm, opcode2, value)) {
        return false;
    }
    core_.arm9_.set_load_interworking(core_.bus_.cp15().load_interworking());
    if (crn == 1u || crn == 2u || crn == 6u || crn == 9u) { // control, cacheable regions, or TCM regions
        core_.bus_.RefreshCpuMaps();
    }
    return true;
}


bool Core::Configure(
    const std::optional<std::filesystem::path>& nds_bios7_path,
    const std::optional<std::filesystem::path>& nds_bios9_path,
    const std::optional<std::filesystem::path>& nds_firmware_path,
    core::DsBootMode boot_mode,
    bool trace_transition,
    std::string& error) {
    if (nds_bios7_path.has_value() && !bus_.LoadBios7(*nds_bios7_path, error)) {
        return false;
    }
    if (nds_bios9_path.has_value() && !bus_.LoadBios9(*nds_bios9_path, error)) {
        return false;
    }
    if (nds_firmware_path.has_value()) {
        if (!bus_.LoadFirmware(*nds_firmware_path, error)) {
            return false;
        }
    } else {
        bus_.LoadDefaultFirmware();
    }
    if (firmware_save_in_memory_) {
        bus_.DetachFirmwareSave();
    }
    bus_.io().wifi().LoadChannelTable(bus_.firmware_image());

    boot_mode_ = boot_mode;
    trace_transition_ = trace_transition;
    configured_ = true;
    return true;
}

void Core::EnableLocalWireless(bool enabled, const std::string& peer_ips, int player) {
    enabled = enabled && !wfc_link_;
    if (enabled && !wifi_link_) {
        peer_ips_ = peer_ips;
        player_ = player;
        wifi_link_ = std::make_unique<UdpWifiLink>(UdpWifiLink::kFirstPort, UdpWifiLink::kPorts, UdpWifiLink::kWaitMs, peer_ips_, player_);
        if (!wifi_link_->open()) {
            std::cerr << "[inds] local wireless off: " << wifi_link_->error() << "\n";
        }
        bus_.io().wifi().set_link(wifi_link_.get());
        // Windows after the first get their own MAC address (they all read the same firmware).
        const uint32_t window = wifi_link_->open() ? wifi_link_->port() - UdpWifiLink::kFirstPort : 0u;
        bus_.io().spi().set_mac_delta(static_cast<uint8_t>(window));
    } else if (!enabled && wifi_link_) {
        bus_.io().wifi().set_link(nullptr);
        bus_.io().spi().set_mac_delta(0u);
        wifi_link_.reset();
    }
    UpdateInfraredLink();
}

void Core::EnableWfc(bool enabled, const std::string& dns) {
    bus_.io().wifi().set_link(nullptr);
    wfc_link_.reset();
    if (enabled) {
        EnableLocalWireless(false);
        wfc_link_ = std::make_unique<WfcAccessPoint>(true, dns);
        if (!wfc_link_->enabled()) std::cerr << "[inds] WFC off: invalid numeric DNS IPv4 address\n";
    }
    bus_.io().wifi().set_link(wfc_link_ ? static_cast<WifiLink*>(wfc_link_.get()) : wifi_link_.get());
}


// Only games with the port take one of its two UDP ports.
void Core::UpdateInfraredLink() {
    GameCard& card = bus_.io().card();
    const bool wanted = wifi_link_ != nullptr && card.Infrared();
    if (wanted && !ir_link_) {
        ir_link_ = std::make_unique<UdpWifiLink>(UdpWifiLink::kInfraredPort, UdpWifiLink::kInfraredPorts, 0, peer_ips_, player_);
        if (!ir_link_->open()) {
            std::cerr << "[inds] infrared off: " << ir_link_->error() << "\n";
        }
    }
    card.set_infrared_link(wanted ? ir_link_.get() : nullptr);
    if (!wanted) {
        ir_link_.reset();
    }
}


bool Core::Initialize(std::string& error) {
    initialized_ = true;
    bus_.gpu3d().set_threaded(true); // the 3D picture renders alongside the CPUs (same result)
    frame_counter_ = 0;
    firmware_menu_frame_counter_ = 0;
    pending_transition_.reset();
    return Reset(error);
}

bool Core::LoadPrimaryRom(const std::filesystem::path& rom_path, std::string& error) {
    if (!FlushSave(error) || (!bus_.dsi_sd() && !bus_.FlushSd(error))) {
        return false; // Keep the previous game's unsaved changes rather than dropping them.
    }
    if (!rom_path.empty()) {
        nds::NdsCartridgeHeaderInfo header{};
        if (!nds::InspectNdsCartridgeHeader(rom_path, header, error)) {
            return false;
        }
        if (!bus_.LoadNdsRom(rom_path, error)) {
            return false;
        }
        std::filesystem::path save_path = rom_path;
        save_path.replace_extension(".sav");
        if (!bus_.io().card().LoadSave(save_path, error)) {
            return false;
        }
        if (save_in_memory_) {
            bus_.io().card().backup().DetachFile();
        }

        nds_header_ = std::move(header);
        nds_rom_loaded_ = true;
    } else {
        bus_.ClearNdsRom();
        bus_.io().card().backup().Clear();
        nds_header_.reset();
        nds_rom_loaded_ = false;
    }

    UpdateInfraredLink();
    nand_title_boot_.reset();
    if (!initialized_ && !Initialize(error)) {
        return false;
    }
    return Reset(error);
}

bool Core::LoadSlot2Rom(const std::filesystem::path& rom_path, std::string& error) {
    gba::GbaCartridgeHeaderInfo header{};
    if (!gba::InspectGbaCartridgeHeader(rom_path, header, error)) {
        return false;
    }
    if (!bus_.LoadSlot2Rom(rom_path, error)) {
        return false;
    }
    if (slot2_save_in_memory_) {
        bus_.slot2_backup().DetachFile();
    }

    slot2_header_ = std::move(header);
    slot2_rom_loaded_ = true;
    return true;
}

bool Core::RunFrame(std::string& error) {
    if (!initialized_) {
        error = "In-house DS core is not initialized";
        return false;
    }
    if (!running_) {
        error = "In-house DS core is not running";
        return false;
    }

    bus_.AdvanceSlot2Rumble();
    bus_.io().sound().ClearSamples();
    if (cpus_active_ && bus_.io().sleeping()) {
        bus_.io().AdvanceClock(kArm7CyclesPerFrame);
        if (!bus_.io().WakeRequested(1)) {
            std::fill(hd_frame_.begin(), hd_frame_.end(), 0xFF000000u);
            std::fill(frame_.begin(), frame_.end(), 0xFF000000u); // everything is off, the screens included
            ++frame_counter_;
            FlushSaveWhenIdle();
            return true;
        }
        bus_.io().WakeUp();
    }
    if (cpus_active_) {
        arm9_.set_trace_frame(frame_counter_);
        arm7_.set_trace_frame(frame_counter_);
        Io& io = bus_.io();
        io.StartLine(0u);
        uint32_t next_lcd_event = kHBlankStartCycle;
        // Short slices of ARM7 cycles; ARM9 runs at twice that clock, or four times in DSi fast mode.
        uint32_t slice = 0u;
        for (uint32_t done = 0u; done < kArm7CyclesPerFrame; done += slice) {
            // A slice never runs past an event, so what the LCD, timers, cartridge and SPI do comes on its exact cycle.
            const bool idle = Idle(0) && Idle(1);
            slice = std::max(std::min({NextSlice(idle), next_lcd_event - done, io.CyclesUntilEvent()}), 1u);
            bus_.BeginMainRamSlice(cycle_balance_[1] < 0);
            if (bus_.model() == ConsoleModel::Dsi && io.MainRamPriority() == 1) {
                // EXMEMCNT.15: sustained ARM7 main-RAM bursts can starve uncached
                // ARM9 instruction fetches. Run the priority owner first to observe
                // its bus requests before granting the other CPU's fetches.
                if (!RunCpu<1>(arm7_, slice, error) ||
                    (!io.dsi_reset_requested() && !io.gba_mode_requested() &&
                     !RunCpu<0>(arm9_, slice * io.Arm9ClockScale(), error))) return false;
            } else if (!RunCpu<0>(arm9_, slice * io.Arm9ClockScale(), error) ||
                       (!io.gba_mode_requested() && !RunCpu<1>(arm7_, slice, error))) {
                return false;
            }
            if (io.dsi_reset_requested()) {
                if (!HandleDsiReset(error)) return false;
                break;
            }
            if (io.gba_mode_requested()) {
                io.ConsumeGbaModeRequest();
                // The ARM7 asked the hardware to restart as a GBA (HALTCNT power-down mode 1).
                core::TransitionEvent event;
                event.from_mode = core::EmuMode::DS;
                event.to_mode = core::EmuMode::GBA;
                event.reason = "DS ARM7 entered GBA mode (HALTCNT)";
                pending_transition_ = event;
                cpus_active_ = false;
                // The GBA core reads the Slot-2 save from disk next: write ours first, then let go of
                // it, so the DS side never flushes a stale copy over what the GBA game saves later.
                // Stopping here when that fails keeps the only copy of it alive.
                if (!FlushSave(error)) {
                    return false;
                }
                bus_.slot2_backup() = ingba::Backup{};
                if (trace_transition_) {
                    std::cout << "[inds] ARM7 wrote HALTCNT GBA mode; switching to GBA\n";
                }
                break;
            }
            if (io.sleeping()) {
                break; // shortcut: the rest of this frame is skipped, so waking starts at line 0
            }
            if (bus_.gpu3d().working()) {
                io.AdvanceGeometry(slice);
            }
            io.AdvanceTimers(slice, idle);
            io.sound().Advance(slice);
            const uint32_t next_done = done + slice;
            if (next_done >= next_lcd_event) {
                AdvanceLcd(done, next_done);
                const uint32_t line_base = (next_done / kCyclesPerLine) * kCyclesPerLine;
                const uint32_t hblank = line_base + kHBlankStartCycle;
                next_lcd_event = next_done < hblank ? hblank : (line_base + kCyclesPerLine);
            }
        }
    }

    ++frame_counter_;
    DumpFrameIfRequested();
    FlushSaveWhenIdle();

    if (ShouldRequestFirmwareSlot2Transition()) {
        ++firmware_menu_frame_counter_;
        if (firmware_menu_frame_counter_ >= kFirmwareSlot2TransitionFrames && !pending_transition_.has_value()) {
            core::TransitionEvent event;
            event.from_mode = core::EmuMode::DS;
            event.to_mode = core::EmuMode::GBA;
            event.reason = "In-house DS firmware selected Slot-2 GBA cartridge boot";
            pending_transition_ = event;
            if (trace_transition_) {
                std::cout << "[inds] queued transition to GBA after firmware Slot-2 selection\n";
            }
        }
    } else {
        firmware_menu_frame_counter_ = 0;
    }

    return true;
}

bool Core::Idle(int cpu) const noexcept {
    const Io& io = bus_.io();
    return (cpu == 0 ? arm9_halted_ : arm7_halted_) && cycle_balance_[static_cast<size_t>(cpu)] == 0 && !io.dma_cycles_pending() &&
        !io.WakeRequested(cpu) && !bus_.gpu3d().working();
}

// Halted CPUs have nothing to interleave, so one slice reaches the next thing that can wake them. Wireless works in batches
// that end with a slice: it gets the end that a row of short slices would have had, so the console runs the same either way.
uint32_t Core::IdleSlice() const noexcept {
    return ((bus_.io().CyclesUntilWifi() - 1u) / kSliceCycles + 1u) * kSliceCycles;
}


// A CPU that only waits for the cartridge while the other one is halted needs no more slices than two halted ones.
uint32_t Core::NextSlice(bool idle) const noexcept {
    if (idle) {
        return IdleSlice();
    }
    const Io& io = bus_.io();
    const uint32_t wait = Idle(1) ? io.CardWait(0, arm9_.state().r[15]) : Idle(0) ? io.CardWait(1, arm7_.state().r[15]) : 0u;
    return wait <= kSliceCycles ? kSliceCycles : std::min(IdleSlice(), wait / kSliceCycles * kSliceCycles);
}


template <int Index>
bool Core::RunCpu(arm::ArmCpu& cpu, uint32_t cycles, std::string& error) {
    Io& io = bus_.io();
    bool& halted = Index == 0 ? arm9_halted_ : arm7_halted_;
    int64_t balance = cycle_balance_[static_cast<size_t>(Index)] + static_cast<int64_t>(cycles) - io.TakeDmaCycles(Index);
    if (balance <= 0) {
        cycle_balance_[static_cast<size_t>(Index)] = balance;
        return true;
    }
    Gpu3d& gpu3d = bus_.gpu3d();
    if (Index == 0 && gpu3d.fifo_overfull()) {
        cycle_balance_[0] = 0; // frozen in the write that found the geometry FIFO full
        return true;
    }
    if (Index == 1 && gpu3d.fifo_overfull() && (cpu.state().r[15] >> 24u) == 2u) {
        // The ARM9's frozen write holds the bus, so the ARM7 gets nothing from main memory either.
        // shortcut: only its program counts; one in its own memory goes on, though its reads of main memory would wait too.
        cycle_balance_[1] = 0;
        return true;
    }
    if (halted) {
        if (!io.WakeRequested(Index)) {
            cycle_balance_[static_cast<size_t>(Index)] = 0;
            return true; // Stays halted for the rest of this slice.
        }
        halted = false;
    }

    arm::CpuState& state = cpu.state();
    Cp15& cp15 = bus_.cp15();
    const bool possible_ram_conflict = Index == 0 && bus_.arm7_used_main_ram();
    io.BeginSlice(Index, balance, cycles);
    const bool ok = cpu.RunNoPrefetch<Index == 0>(
        balance,
        [&]() {
            if ((state.cpsr & arm::kCpsrIrqDisableBit) == 0u && io.IrqAsserted(Index)) {
                const uint32_t vector_base = Index == 0 ? cp15.exception_base() : 0u;
                cpu.EnterException(arm::kCpuModeIrq, vector_base + kIrqVectorOffset, false, state.r[15] + 4u, true);
            }
            if constexpr (Index == 0) {
                if (possible_ram_conflict && (state.r[15] >> 24u) == 2u && bus_.Arm9MainRamCodeBlocked(state.r[15])) {
                    balance = 0; // a denied fetch does not accrue execution credit
                }
            }
        },
        [&](int64_t& cur_balance) -> bool {
            if constexpr (Index == 0) {
                if (gpu3d.fifo_overfull()) {
                    cur_balance = 0;
                    return true;
                }
                if (cp15.ConsumeHaltRequest()) {
                    if (cur_balance <= 0) {
                        halted = true;
                        return true;
                    }
                    if (!io.WakeRequested(0)) {
                        halted = true;
                        cur_balance = 0;
                        return true;
                    }
                }
            } else {
                if (io.dsi_reset_requested()) return true;
                if (io.gba_mode_requested()) {
                    halted = io.ConsumeArm7HaltRequest();
                    return true;
                }
                if (io.ConsumeArm7HaltRequest()) {
                    if (cur_balance <= 0) {
                        halted = true;
                        return true;
                    }
                    if (!io.WakeRequested(1)) {
                        halted = true;
                        cur_balance = 0;
                        return true;
                    }
                }
            }
            return false;
        });
    io.EndSlice(Index);
    cycle_balance_[static_cast<size_t>(Index)] = balance;
    if (!ok) {
        error = cpu.last_error();
        return false;
    }
    return true;
}


void Core::SetTouch(bool down, uint32_t x, uint32_t y) {
    uint16_t adc_x = 0u;
    uint16_t adc_y = 0u;
    if (down) {
        // Invert the firmware's ADC-to-pixel mapping from its two calibration points (user settings 58h-63h).
        const std::vector<uint8_t>& firmware = bus_.firmware_image();
        int32_t adc1[2] = {0, 0}, adc2[2] = {4095, 4095}, scr1[2] = {0, 0}, scr2[2] = {255, 191};
        if (const size_t user = CurrentUserSettings(firmware)) {
            const auto read16 = [&](size_t at) { return static_cast<int32_t>(firmware[at] | (firmware[at + 1u] << 8u)); };
            const int32_t cal[8] = {read16(user + 0x58u), read16(user + 0x5Au), firmware[user + 0x5Cu], firmware[user + 0x5Du],
                read16(user + 0x5Eu), read16(user + 0x60u), firmware[user + 0x62u], firmware[user + 0x63u]};
            if (cal[0] != cal[4] && cal[1] != cal[5] && cal[2] != cal[6] && cal[3] != cal[7]) {
                adc1[0] = cal[0]; adc1[1] = cal[1]; scr1[0] = cal[2]; scr1[1] = cal[3];
                adc2[0] = cal[4]; adc2[1] = cal[5]; scr2[0] = cal[6]; scr2[1] = cal[7];
            }
        }
        const auto to_adc = [&](uint32_t axis, uint32_t pixel) {
            const int32_t adc = adc1[axis] + (static_cast<int32_t>(pixel) - scr1[axis]) * (adc2[axis] - adc1[axis]) / (scr2[axis] - scr1[axis]);
            return static_cast<uint16_t>(std::clamp(adc, 0, 4095));
        };
        adc_x = to_adc(0u, std::min(x, kScreenWidth - 1u));
        adc_y = to_adc(1u, std::min(y, kScreenHeight - 1u));
    }
    bus_.io().SetTouch(down, adc_x, adc_y);
}


void Core::SetVideoOptions(int scale, bool texture_filter, bool widescreen) {
    bus_.gpu3d().SetVideoOptions(scale, texture_filter, widescreen);
    const uint32_t s = video_scale();
    if (s == 1) { hd_frame_.clear(); return; }
    const size_t count = kScreenWidth * kScreenHeight * 2u * s * s;
    if (hd_frame_.size() == count) return;
    hd_frame_.resize(count);
    for (uint32_t y = 0; y < kScreenHeight * 2u * s; ++y) for (uint32_t x = 0; x < kScreenWidth * s; ++x)
        hd_frame_[y * kScreenWidth * s + x] = frame_[(y / s) * kScreenWidth + x / s];
}


void Core::RenderLine(uint32_t line) {
    const uint16_t powcnt = bus_.io().powcnt(0);
    uint32_t* top = &frame_[line * kScreenWidth];
    uint32_t* bottom = &frame_[(kScreenHeight + line) * kScreenWidth];
    if ((powcnt & 1u) == 0u) {
        std::fill(top, top + kScreenWidth, 0xFF000000u); // LCDs off
        std::fill(bottom, bottom + kScreenWidth, 0xFF000000u);
        if (!hd_frame_.empty()) {
            const uint32_t s = video_scale();
            std::fill_n(hd_frame_.data() + line * kScreenWidth * s * s, kScreenWidth * s * s, 0xFF000000u);
            std::fill_n(hd_frame_.data() + (kScreenHeight + line) * kScreenWidth * s * s, kScreenWidth * s * s, 0xFF000000u);
        }
        return;
    }
    const bool a_on_top = (powcnt & 0x8000u) != 0u; // POWCNT1 display swap
    bus_.engine(0).RenderLine(line, (powcnt & 2u) != 0u, a_on_top ? top : bottom);
    bus_.engine(1).RenderLine(line, (powcnt & 0x200u) != 0u, a_on_top ? bottom : top);
    if (!hd_frame_.empty()) {
        const uint32_t s = video_scale();
        uint32_t* hd_top = hd_frame_.data() + line * kScreenWidth * s * s;
        uint32_t* hd_bottom = hd_top + kScreenHeight * kScreenWidth * s * s;
        bus_.engine(0).RenderLineHd(line, (powcnt & 2u) != 0u, a_on_top ? top : bottom, a_on_top ? hd_top : hd_bottom, s);
        bus_.engine(1).RenderLineHd(line, (powcnt & 0x200u) != 0u, a_on_top ? bottom : top, a_on_top ? hd_bottom : hd_top, s);
    }
}


void Core::FlushSaveWhenIdle() {
    // Save after the game has stopped writing for a second, so bursts of page writes cost one file write.
    constexpr uint32_t kIdleFrames = 60u;
    const Backup& backup = bus_.io().card().backup();
    const ingba::Backup& slot2 = bus_.slot2_backup();
    const uint64_t firmware = bus_.io().firmware_revision();
    const uint64_t revision = backup.file().revision() + slot2.file().revision() + firmware; // all only ever grow
    if (revision != save_revision_) {
        save_revision_ = revision;
        save_idle_frames_ = 0u;
    } else if ((backup.file().dirty() || (!slot2_save_in_memory_ && slot2.file().dirty()) || FirmwareUnsaved() ||
                   bus_.io().rtc().clock().changed()) &&
               ++save_idle_frames_ >= kIdleFrames) {
        std::string error;
        if (!FlushSave(error)) {
            std::cerr << "[inds] " << error << "\n";
            save_idle_frames_ = 0u; // retry after another quiet second
        }
    }
}


bool Core::FirmwareUnsaved() const noexcept {
    return !firmware_save_in_memory_ && !bus_.firmware_save_path().empty() &&
        bus_.io().firmware_revision() != firmware_flushed_revision_;
}


bool Core::FlushSave(std::string& error) {
    // All saves are attempted; the first error is reported.
    std::string slot2_error;
    std::string firmware_error;
    std::string clock_error;
    const bool card = bus_.io().card().backup().Flush(error);
    const bool slot2 = slot2_save_in_memory_ || bus_.slot2_backup().Flush(slot2_error);
    const bool clock = bus_.io().rtc().clock().Flush(clock_error);
    bool firmware = true;
    const uint64_t firmware_revision = bus_.io().firmware_revision();
    if (FirmwareUnsaved()) {
        firmware = core::WriteFileReplacing(bus_.firmware_save_path(), bus_.firmware_image(), firmware_error);
        if (firmware) {
            firmware_flushed_revision_ = firmware_revision;
        }
    }
    if (card && !slot2) {
        error = slot2_error;
    } else if (card && slot2 && !firmware) {
        error = firmware_error;
    } else if (card && slot2 && firmware && !clock) {
        error = clock_error;
    }
    return card && slot2 && firmware && clock;
}


void Core::DumpFrameIfRequested() const {
    // Debug aid: EMUGBDS_DUMP_DS_FRAME=N writes both screens of frame N to build/debug-ds-frame.ppm.
    const char* dump_frame = std::getenv("EMUGBDS_DUMP_DS_FRAME");
    if (dump_frame == nullptr || std::strtoull(dump_frame, nullptr, 10) != frame_counter_) {
        return;
    }
    if (FILE* output = std::fopen("build/debug-ds-frame.ppm", "wb")) {
        std::fprintf(output, "P6\n%u %u\n255\n", kScreenWidth, kScreenHeight * 2u);
        for (uint32_t color : frame_) {
            const uint8_t rgb[3] = {static_cast<uint8_t>(color), static_cast<uint8_t>(color >> 8u), static_cast<uint8_t>(color >> 16u)};
            std::fwrite(rgb, sizeof(rgb), 1u, output);
        }
        std::fclose(output);
    }
}


void Core::AdvanceLcd(uint32_t from, uint32_t to) {
    Io& io = bus_.io();
    for (uint32_t line = from / kCyclesPerLine; line * kCyclesPerLine <= to; ++line) {
        const uint32_t line_start = line * kCyclesPerLine;
        if (line_start > from && line_start < kArm7CyclesPerFrame) {
            io.StartLine(static_cast<uint16_t>(line)); // Line 0 starts with the frame.
        }
        const uint32_t hblank = line_start + kHBlankStartCycle;
        if (hblank > from && hblank <= to) {
            if (line < kScreenHeight) {
                RenderLine(line); // The line is drawn by the time H-Blank starts.
            }
            io.AdvanceDsiCameraLine();
            io.StartHBlank();
        }
    }
}


bool Core::Reset(std::string& error) {
    return ResetSystem(error, false);
}

bool Core::HandleDsiReset(std::string& error) {
    std::array<uint8_t, 0x400> parameters{};
    for (uint32_t i = 0; i < parameters.size(); ++i) parameters[i] = bus_.arm7().Read8(0x02000000u + i);
    std::array<uint8_t, 0x20> block{};
    std::copy_n(parameters.begin() + 0x300, block.size(), block.begin());
    const auto request = (bus_.io().dsi_boot_flag() & 1u) ? DsiAutoLoad::Parse(block) : std::nullopt;
    if (nand_title_boot_) {
        // Explicit direct-title mode handles the documented firmware handoff.
        // Firmware boot mode instead re-enters the supplied BIOS/bootloader.
        std::string path;
        if (request && request->new_title != 0) {
            const unsigned type = (request->flags >> 1) & 7u;
            if (type != 3) { error = "DSi direct warmboot supports installed NAND titles only"; running_ = false; return false; }
            DsiNandFs fs(*bus_.dsi_nand());
            if (!fs.Mount(error) || !fs.FindTitleContent(request->new_title, path, error)) { running_ = false; return false; }
        }
        nand_title_boot_->path = path;
    }
    if (!ResetSystem(error, true)) return false;
    for (uint32_t i = 0; i < parameters.size(); ++i) bus_.arm7().Write8(0x02000000u + i, parameters[i]);
    bus_.arm7().Write8(0x02FFFDFAu, bus_.io().dsi_boot_flag() | 0x80u);
    return true;
}

bool Core::ResetSystem(std::string& error, bool warm) {
    saves_fit_ = true;
    bus_.ResetMemory(warm);
    arm9_.Reset();
    arm7_.Reset();
    arm9_.set_load_interworking(true);
    arm9_.WriteCpsr(kCpsrSvc);
    arm7_.WriteCpsr(kCpsrSvc);
    arm9_halted_ = false;
    arm7_halted_ = false;
    cycle_balance_ = {};
    firmware_flushed_revision_ = 0u; // ResetMemory resets the SPI revision with the rest of the I/O
    cpus_active_ = false;
    firmware_running_ = false;
    pending_transition_.reset();
    firmware_menu_frame_counter_ = 0;

    const bool dsi_boot = bus_.model() == ConsoleModel::Dsi;
    const bool can_run_firmware = (dsi_boot || boot_mode_ == core::DsBootMode::DsFirmware) && bus_.HasBios9() && bus_.HasBios7() &&
        bus_.HasFirmware() && (!dsi_boot || (bus_.dsi_nand() && bus_.dsi_nand()->sector_count()));
    if (!nand_title_boot_ && menu_boot_ && !can_run_firmware) {
        error = "The DS menu needs both DS BIOS files and the DS firmware";
        running_ = false;
        return false;
    }
    if (nand_title_boot_) {
        if (!DirectBootTwlTitle(error)) { running_ = false; return false; }
        cpus_active_ = true;
    } else if (nds_header_.has_value() && nds_rom_loaded_ && !(menu_boot_ && can_run_firmware)) {
        // A loaded cartridge is direct-booted unless the DS menu was asked for.
        if (!DirectBoot(error)) {
            running_ = false;
            return false;
        }
        cpus_active_ = true;
    } else {
        arm9_.state().r[15] = bus_.HasBios9() ? MemoryBus::kArm9BiosBase : MemoryBus::kMainRamBase;
        arm7_.state().r[15] = bus_.HasBios7() ? 0u : MemoryBus::kMainRamBase;
        // Firmware boot: both CPUs start at their reset vectors and run the real BIOS and firmware,
        // which boot a Slot-1 card themselves, or start a Slot-2 game by writing HALTCNT GBA mode.
        firmware_running_ = can_run_firmware;
        cpus_active_ = firmware_running_;
        if (can_run_firmware && dsi_boot && bus_.HasBlankDsiStage1() && !HleDsiStage1(error)) {
            running_ = false;
            return false;
        }
    }

    running_ = configured_;
    return true;
}

bool Core::HleDsiStage1(std::string& error) {
    auto& nand = *bus_.dsi_nand();
    DsiNand::Sector info{};
    if (!nand.ReadSectors(1, 1, info.data())) { error = "DSi Stage-2 header cannot be read"; return false; }
    bus_.io().RecordDsiBootRead(1);
    // Retail bootcode needs the RSA boot-info key from the missing Stage-1 ROM.
    // A blank signature permits original, plaintext diagnostic programs only.
    if (std::any_of(info.begin() + 0x100, info.begin() + 0x180, [](uint8_t b) { return b != 0; })) {
        error = "DSi HLE Stage-1: encrypted Stage-2 requires boot RSA/AES material absent from the supplied post-boot BIOS dumps";
        return false;
    }
    const auto word = [&](unsigned at) {
        return uint32_t(info[at]) | (uint32_t(info[at + 1]) << 8) |
            (uint32_t(info[at + 2]) << 16) | (uint32_t(info[at + 3]) << 24);
    };
    std::array<std::vector<uint8_t>, 2> code;
    std::array<uint32_t, 2> entry{};
    for (unsigned cpu = 0; cpu < 2; ++cpu) {
        const unsigned at = 0x20 + cpu * 0x10;
        const uint32_t offset = word(at), size = word(at + 4), padded = word(at + 12);
        entry[cpu] = word(at + 8);
        if ((offset & 511u) || !size || padded < size || padded > 0x40000u || (padded & 511u) ||
            entry[cpu] != 0x037B8000u || size > 0x40000u) {
            error = "Invalid or unsupported DSi Stage-2 binary range"; return false;
        }
        code[cpu].resize(padded);
        if (!nand.ReadSectors(offset / 512, padded / 512, code[cpu].data())) {
            error = "DSi Stage-2 binary lies outside NAND"; return false;
        }
        bus_.io().RecordDsiBootRead(padded / 512);
        code[cpu].resize(size);
    }
    // Separate physical banks give the two CPUs independent code at the same VA.
    bus_.arm9().Write32(0x04004008u, 0x8307B100u);
    bus_.arm7().Write32(0x04004008u, 0x93FFFB06u);
    bus_.arm9().Write8(0x04000247u, 0u); // ARM9 stacks use old shared WRAM; ARM7 has its private WRAM.
    bus_.arm9().Write32(0x04004044u, 0x8C888480u);
    bus_.arm9().Write32(0x04004048u, 0x9C989490u);
    bus_.arm9().Write32(0x0400404Cu, 0x8D898581u);
    bus_.arm9().Write32(0x04004050u, 0x9D999591u);
    bus_.arm9().Write32(0x04004058u, 0x080037B8u);
    bus_.arm7().Write32(0x0400405Cu, 0x080037B8u);
    for (unsigned cpu = 0; cpu < 2; ++cpu) {
        auto& memory = cpu == 0 ? static_cast<arm::IBus&>(bus_.arm9()) : static_cast<arm::IBus&>(bus_.arm7());
        for (size_t i = 0; i < code[cpu].size(); ++i) memory.Write8(entry[cpu] + static_cast<uint32_t>(i), code[cpu][i]);
    }
    if (nand.identity()) {
        const auto keys = DsiCrypto::DeriveNandKeys(nand.identity()->console, nand.identity()->cid);
        for (unsigned i = 0; i < 16; ++i) {
            bus_.arm7().Write8(0x040044D0u + i, keys.key[i]);
            bus_.arm7().Write8(0x03FFE6E4u + i, nand.identity()->cid[i]);
        }
    }
    bus_.arm7().Write16(0x04004000u, 0x0101u);
    bus_.arm9().Write16(0x04004004u, 0x85u);
    bus_.cp15().Write(0, 1, 0, 0, bus_.cp15().control() | (1u << 18));
    bus_.RefreshCpuMaps();
    StartCpu(arm9_, entry[0], {0x03003FC0u, 0x03003FA0u, 0x03003F00u});
    StartCpu(arm7_, entry[1], {0x0380FFDCu, 0x0380FFB0u, 0x0380FF00u});
    return true;
}

const std::string& Core::nand_title_path() const noexcept {
    static const std::string empty;
    return nand_title_boot_ ? nand_title_boot_->path : empty;
}

std::optional<uint64_t> Core::active_nand_title_id() const noexcept {
    if (!running_ || !nand_title_boot_) return std::nullopt;
    const uint64_t id = nand_title_boot_->id;
    // All regional Launcher titles share 00030017-484E41xx.
    if (id == 0u || (id >> 8u) == 0x00030017484E41ull) return std::nullopt;
    return id;
}

bool Core::LoadNandTitle(const std::string& path, std::string& error) {
    if (bus_.model() != ConsoleModel::Dsi || !bus_.dsi_nand() || !bus_.dsi_nand()->sector_count()) {
        error = "TWL title direct boot requires DSi mode and a loaded NAND"; return false;
    }
    if (!configured_) { error = "Configure the core before selecting a NAND title"; return false; }
    nand_title_boot_ = std::make_unique<NandTitleBoot>();
    nand_title_boot_->path = path;
    return initialized_ ? Reset(error) : Initialize(error);
}

bool Core::DirectBootTwlTitle(std::string& error) {
    DsiNandFs fs(*bus_.dsi_nand());
    std::vector<uint8_t> bytes, normal, serial, twlcfg;
    if (!fs.Mount(error) || (nand_title_boot_->path.empty() && !fs.FindLauncherContent(nand_title_boot_->path, error)) ||
        !fs.ReadFile(nand_title_boot_->path, bytes, error) || !fs.ReadHardwareInfo(normal, serial, error) ||
        !fs.ReadSystemSettings(twlcfg, error)) return false;
    nds::NdsCartridgeHeaderInfo header;
    if (!nds::InspectNdsCartridgeHeader(bytes.data(), bytes.size(), header, error)) return false;
    if (header.unit_code != 2 && header.unit_code != 3) { error = "NAND title is not a TWL executable"; return false; }
    core::RomImage image(std::move(bytes));
    if (!DirectBootBinary(image, header, true, error)) return false;
    nand_title_boot_->hash = image.Hash();
    nand_title_boot_->id = header.title_id;
    const auto put = [&](uint32_t dest, const uint8_t* source, size_t size) {
        for (size_t i = 0; i < size; ++i) bus_.arm7().Write8(dest + static_cast<uint32_t>(i), source[i]);
    };
    auto& cpu = bus_.arm7();
    // GBATEK boot handoff: the public modcrypt KeyX prefix is left by ROM.
    // Each title supplies its own remaining KeyX/KeyY words.
    constexpr char modcrypt_prefix[] = "Nintendo";
    for (unsigned i = 0; i < 8; ++i) cpu.Write8(0x04004450u + i, static_cast<uint8_t>(modcrypt_prefix[i]));
    if (bus_.dsi_nand()->identity()) {
        const auto& identity = *bus_.dsi_nand()->identity();
        const auto keys = DsiCrypto::DeriveNandKeys(identity.console, identity.cid);
        // Preserve the documented boot-ROM inputs too: the NAND driver
        // rewrites the last KeyY word, which regenerates the normal key.
        put(0x040044E0u, keys.key_x.data(), 16);
        put(0x040044F0u, keys.key_y.data(), 16);
        put(0x02FFD7BCu, identity.cid.data(), 16);
        // GBATEK's public, console-specific ES KeyX construction. The secret
        // KeyY is supplied separately by the user's BIOS, not by this program.
        cpu.Write32(0x04004480u, 0x4E00004Au);
        cpu.Write32(0x04004484u, 0x4A00004Eu);
        cpu.Write32(0x04004488u, cpu.Read32(0x04004D04u) ^ 0xC80C4B72u);
        cpu.Write32(0x0400448Cu, cpu.Read32(0x04004D00u));
    }
    // GBATEK DSi Main RAM handoff: TWLCFG settings at 02000400h (bytes 088h..287h)
    // and HWINFO data at 02000600h and 02FFFD68h.
    if (twlcfg.size() >= 0x1B0) put(0x02000400u, twlcfg.data() + 0x88, std::min<size_t>(0x200u, twlcfg.size() - 0x88));
    if (normal.size() >= 0x9C) put(0x02000600u, normal.data() + 0x88, 0x14);
    if (serial.size() >= 0xA0) put(0x02FFFD68u, serial.data() + 0x88, 0x18);
    cpu.Write16(0x02FFFC40u, 3u); // SD/MMC title boot
    cpu.Write32(0x02FFFDFCu, 0x02000400u);
    // GBATEK title-list handoff. The SDK reset API searches this list before
    // writing TLNC; menu icons alone do not make installed titles launchable.
    std::vector<DsiNandFs::Entry> groups;
    if (!fs.ListDirectory("/title", groups, error)) return false;
    const auto hex_name = [](const DsiNandFs::Entry& e) {
        return e.directory && e.name.size() == 8 && e.name.find_first_not_of("0123456789abcdef") == std::string::npos;
    };
    std::sort(groups.begin(), groups.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    unsigned title_count = 0;
    for (const auto& group : groups) {
        if (!hex_name(group) || group.name == "0003000f" || group.name == "00030017") continue;
        std::vector<DsiNandFs::Entry> titles;
        if (!fs.ListDirectory("/title/" + group.name, titles, error)) return false;
        std::sort(titles.begin(), titles.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        for (const auto& title : titles) {
            if (!hex_name(title) || title_count >= 0x76) continue;
            const uint64_t id = std::stoull(group.name + title.name, nullptr, 16);
            std::string path;
            std::vector<uint8_t> metadata;
            if (!fs.FindTitleContent(id, path, error) || !fs.ReadFile(path, metadata, error, 0x240) || metadata.size() < 0x240) {
                error.clear(); continue;
            }
            const auto word = [&](unsigned offset) {
                return uint32_t(metadata[offset]) | (uint32_t(metadata[offset + 1]) << 8) |
                    (uint32_t(metadata[offset + 2]) << 16) | (uint32_t(metadata[offset + 3]) << 24);
            };
            if ((uint64_t(word(0x234)) << 32 | word(0x230)) != id) continue;
            const bool same_maker = header.maker_code.size() == 2 && metadata[0x10] == static_cast<uint8_t>(header.maker_code[0]) &&
                metadata[0x11] == static_cast<uint8_t>(header.maker_code[1]);
            const bool jump = (metadata[0x1D] & 1) || id == header.title_id;
            if (!same_maker && !jump) continue;
            const auto flag = [&](uint32_t address, bool value) {
                if (value) cpu.Write8(address + title_count / 8, cpu.Read8(address + title_count / 8) | (1u << (title_count & 7)));
            };
            flag(0x02FFD810, same_maker && word(0x238));
            flag(0x02FFD820, same_maker && word(0x23C));
            flag(0x02FFD830, jump);
            flag(0x02FFD840, same_maker);
            for (unsigned i = 0; i < 8; ++i) cpu.Write8(0x02FFD850u + title_count * 8 + i, static_cast<uint8_t>(id >> (i * 8)));
            ++title_count;
        }
    }
    cpu.Write8(0x02FFD800u, static_cast<uint8_t>(title_count));
    // Firmware MAC and channel mask; settings themselves were copied by the shared loader.
    const auto& firmware = bus_.firmware_image();
    if (firmware.size() >= 0x3E) put(0x02FFFCF4u, firmware.data() + 0x36, 8);
    // Stage-1 ARM9 BIOS copies its eight 128-byte RSA-1024 public keys (BIOS:FFFF87F4h..FFFF8BF3h)
    // into ARM9 ITCM at 01FFC400h before locking out the upper 32 KiB BIOS.
    const auto& bios9 = bus_.bios9_image();
    if (bios9.size() >= 0x8BF4u) {
        for (size_t i = 0; i < 0x400u; ++i) {
            bus_.arm9().Write8(0x01FFC400u + static_cast<uint32_t>(i), bios9[0x87F4u + i]);
        }
    }
    // Remaining boot-ROM tables are copied from the user's BIOS images, never
    // embedded in the emulator. They are used by the title's filesystem services.
    const auto copy_bios9 = [&](size_t source, uint32_t destination, size_t length) {
        if (source + length <= bios9.size()) {
            for (size_t i = 0; i < length; ++i) bus_.arm9().Write8(destination + static_cast<uint32_t>(i), bios9[source + i]);
        }
    };
    copy_bios9(0x9920, 0x01FFC800, 0x80);
    copy_bios9(0x99A0, 0x01FFC894, 0x1048);
    copy_bios9(0xA9E8, 0x01FFD8DC, 0x1048);
    const auto& bios7 = bus_.bios7_image();
    if (bios7.size() >= 0x8318) put(0x0380F010, bios7.data() + 0x8308, 16);
    for (const auto& table : {std::array<uint32_t, 3>{0x8188, 0x0380C400, 0x200},
        {0xB5D8, 0x0380C600, 0x40}, {0xC6D0, 0x0380C654, 0x1048}, {0xD718, 0x0380D69C, 0x1048}}) {
        if (size_t(table[0]) + table[2] <= bios7.size()) put(table[1], bios7.data() + table[0], table[2]);
    }
    // GBATEK "DSi SD/MMC Device List": header[1D4h] points to the 400h-byte ARM7 Device List;
    // offset 3C0h (64 bytes) holds the booted title's AppFileName ("nand:/title/.../000000xx.app")
    // so the title can mount its own NitroFS ("rom:") archive from eMMC.
    const uint32_t devlist_addr = bus_.arm9().Read32(0x02FFE1D4u);
    if (devlist_addr >= 0x02000000u && devlist_addr < 0x04000000u - 0x400u && !nand_title_boot_->path.empty()) {
        const std::string app_name = "nand:" + nand_title_boot_->path;
        for (uint32_t i = 0; i < 0x40u; ++i) {
            cpu.Write8(devlist_addr + 0x3C0u + i, i < app_name.size() ? static_cast<uint8_t>(app_name[i]) : 0u);
        }
    }
    // Preserve the documented eMMC transfer state for software reusing the boot handle.
    const auto csd = DsiSdMmc::CardSpecificData(bus_.dsi_nand()->sector_count());
    put(0x02FFD7CCu, csd.data() + 1, 15);
    cpu.Write8(0x02FFD7DBu, 0);
    cpu.Write32(0x02FFD7DCu, 0x80FF8080u); // ready OCR, byte addressing
    cpu.Write32(0x02FFD7E0u, 0x400u); // dummy MMC SCR: four-bit bus
    cpu.Write16(0x02FFD7E8u, 1); cpu.Write16(0x02FFD7EAu, 1); // RCA and MMC type
    cpu.Write32(0x02FFD7F4u, 0x900); // ready, transfer state
    cpu.Write16(0x02FFD7F8u, 0x100); cpu.Write16(0x02FFD7FAu, 0x40E0);
    cpu.Write16(0x02FFD7FEu, 1); // internal eMMC port
    bus_.io().PrepareDsiNandDirectBoot(); // keep the real controller consistent with the RAM boot handle
    return true;
}

bool Core::DirectBoot(std::string& error) {
    bus_.io().card().EnterMainDataMode(); // where the BIOS card boot would have left it
    return DirectBootBinary(bus_.nds_rom(), *nds_header_, false, error);
}

bool Core::DirectBootBinary(const core::RomImage& rom, const nds::NdsCartridgeHeaderInfo& header,
                            bool nand_title, std::string& error) {
    bool twl = bus_.model() == ConsoleModel::Dsi && (header.unit_code == 2 || header.unit_code == 3);
    if (twl) {
        const auto missing = [&](uint32_t offset, uint32_t size) {
            if (!size || offset > rom.size() || size > rom.size() - offset) return true;
            const auto* begin = rom.data() + offset;
            return std::all_of(begin, begin + size, [](uint8_t b) { return b == 0; }) ||
                   std::all_of(begin, begin + size, [](uint8_t b) { return b == 0xFF; });
        };
        // Cartridge filler heuristics do not apply to installed executables:
        // a NAND title can legitimately have a small zero-filled data extension.
        // The shared copy routine still checks every NAND source/RAM range.
        const bool stripped = !header.has_dsi_header ||
            (!nand_title && missing(header.arm9i_rom_offset, header.arm9i_size)) ||
            (!nand_title && missing(header.arm7i_rom_offset, header.arm7i_size)) ||
            (!nand_title && header.arm9i_size >= 32 && header.arm7i_size >= 32 &&
             std::memcmp(rom.data() + header.arm9i_rom_offset, rom.data() + header.arm7i_rom_offset, 32) == 0);
        if (stripped) {
            if (header.unit_code == 3 || nand_title) {
                error = "DSi-only executable has stripped, missing or corrupt TWL regions"; return false;
            }
            twl = false;
            std::cout << "[inds] stripped TWL regions: using NTR direct boot (4 MiB RAM)\n";
        }
    }
    if (bus_.model() == ConsoleModel::Dsi && !twl) {
        bus_.io().spi().set_dsi_mode(false);
        bus_.arm9().Write16(0x04004004u, 0x84u);       // NTR ARM9 clock
        bus_.arm7().Write16(0x04004000u, 0x0703u);   // select separate NTR BIOSes and lock TWL BIOS/identity
        bus_.arm9().Write32(0x04004008u, 0x03003000u); // 4 MiB mirrors, NTR hardware, SCFG locked
        bus_.arm7().Write32(0x04004008u, 0x12A03000u);
    }
    DsiCrypto::Block modcrypt_key{};
    if (twl) {
        bus_.io().spi().set_dsi_mode(true);
        bus_.arm9().Write32(0x04004008u, 0x8307B100u);
        bus_.arm7().Write32(0x04004008u, 0x93FFFB06u);
        bus_.arm9().Write16(0x04004004u, 0x85u);
        bus_.arm7().Write16(0x04004000u, 0x0101u);
        for (unsigned i = 0; i < 8; ++i) bus_.arm9().Write32(0x04004040u + i * 4, header.mbk[i]);
        for (unsigned i = 0; i < 3; ++i) bus_.arm7().Write32(0x04004054u + i * 4, header.arm7_mbk[i]);
        bus_.arm7().Write32(0x04004060u, header.mbk[8]);
        bus_.arm9().Write8(0x04000247u, header.dsi_wramcnt);
        if ((header.dsi_flags & 4) || (header.dsi_application_flags & 0x80)) {
            for (unsigned i = 0; i < 16; ++i) modcrypt_key[i] = rom[i];
        } else {
            DsiCrypto::Block x{'N', 'i', 'n', 't', 'e', 'n', 'd', 'o'}, y{};
            for (unsigned i = 0; i < 4; ++i) { x[8 + i] = rom[0xC + i]; x[12 + i] = rom[0xF - i]; }
            for (unsigned i = 0; i < 16; ++i) y[i] = rom[0x350 + i];
            modcrypt_key = DsiCrypto::ScrambleKey(x, y);
        }
        for (unsigned area = 0; area < 2; ++area) {
            if (header.modcrypt_offset[area] > rom.size() || header.modcrypt_size[area] > rom.size() - header.modcrypt_offset[area]) {
                error = "DSi modcrypt area lies outside the ROM image"; return false;
            }
        }
    }
    const auto copy = [&](arm::IBus& bus, uint32_t rom_offset, uint32_t ram_address, uint32_t size, const char* what) {
        if (rom_offset > rom.size() || size > rom.size() - rom_offset) {
            error = std::string("NDS ") + what + " binary lies outside the ROM image";
            return false;
        }
        if (twl && size && std::strcmp(what, "header") != 0) {
            if (ram_address < 0x02000000u || ram_address >= 0x04000000u || size > 0x04000000u - ram_address) {
                error = std::string("Invalid DSi ") + what + " RAM range"; return false;
            }
            std::vector<uint8_t> bytes(size);
            for (uint32_t i = 0; i < size; ++i) bytes[i] = rom[rom_offset + i];
            if (header.dsi_flags & 2) for (unsigned area = 0; area < 2; ++area) {
                const uint64_t start = header.modcrypt_offset[area], end = start + header.modcrypt_size[area];
                const uint64_t low = std::max<uint64_t>(rom_offset, start), high = std::min<uint64_t>(uint64_t{rom_offset} + size, end);
                if (low >= high) continue;
                const uint64_t aligned = start + ((low - start) & ~uint64_t{15});
                DsiCrypto::Block iv{};
                for (unsigned i = 0; i < 16; ++i) iv[i] = rom[0x300 + area * 0x14 + i];
                iv = DsiCrypto::Reverse(iv);
                DsiCrypto::AddCounter(iv, (aligned - start) / 16);
                iv = DsiCrypto::Reverse(iv);
                // Generate only the required keystream; overlapping areas apply both transforms.
                std::vector<uint8_t> stream(static_cast<size_t>(high - aligned), 0);
                DsiCrypto::CryptCtrDsi(modcrypt_key, iv, stream.data(), stream.data(), stream.size());
                for (uint64_t at = low; at < high; ++at) bytes[static_cast<size_t>(at - rom_offset)] ^= stream[static_cast<size_t>(at - aligned)];
            }
            for (uint32_t i = 0; i < size; ++i) bus.Write8(ram_address + i, bytes[i]);
            return true;
        }
        const bool patched = bus_.dldi_patched() && &bus == &bus_.arm9();
        for (uint32_t i = 0u; i < size; ++i) {
            bus.Write8(ram_address + i, patched ? bus_.io().card().RomByte(rom_offset + i) : rom[rom_offset + i]);
        }
        return true;
    };

    // shortcut: approximates the firmware's CP15 handoff (TCMs on, DTCM above the ITCM window,
    // high vectors); boot code reprograms CP15 itself, so this only has to be usable.
    Cp15& cp15 = bus_.cp15();
    cp15.Write(0u, 9u, 1u, 1u, 0x00000020u);             // ITCM: 32 MiB virtual size from 0
    cp15.Write(0u, 9u, 1u, 0u, kBootDtcmBase | 0x0Au);   // DTCM: 16 KiB, outside the ITCM window
    cp15.Write(0u, 1u, 0u, 0u, cp15.control() | (1u << 16) | (1u << 18));
    bus_.RefreshCpuMaps();

    if (!copy(bus_.arm9(), 0u, kHeaderCopyAddress, std::min<uint32_t>(kHeaderCopySize, static_cast<uint32_t>(rom.size())), "header") ||
        !copy(bus_.arm9(), header.arm9_rom_offset, header.arm9_ram_address, header.arm9_size, "ARM9") ||
        !copy(bus_.arm7(), header.arm7_rom_offset, header.arm7_ram_address, header.arm7_size, "ARM7")) {
        return false;
    }
    if (twl && (!copy(bus_.arm9(), 0, 0x02FFE000u, 0x1000u, "header") ||
        !copy(bus_.arm9(), 0, 0x02FFC000u, 0x1000u, "header") ||
        !copy(bus_.arm9(), header.arm9i_rom_offset, header.arm9i_load_address, header.arm9i_size, "ARM9i") ||
        !copy(bus_.arm7(), header.arm7i_rom_offset, header.arm7i_load_address, header.arm7i_size, "ARM7i"))) return false;
    // What the BIOS and firmware leave in main RAM for the game (GBATEK "NDS BIOS RAM Usage").
    const uint32_t chip_id = bus_.io().card().ChipId();
    const uint16_t header_crc = rom.size() >= 0x160u ? static_cast<uint16_t>(rom[0x15Eu] | (rom[0x15Fu] << 8u)) : 0u;
    const uint16_t secure_crc = rom.size() >= 0x6Eu ? static_cast<uint16_t>(rom[0x6Cu] | (rom[0x6Du] << 8u)) : 0u;
    for (uint32_t base : {0x027FF800u, 0x027FFC00u}) {
        bus_.arm9().Write32(base + 0x0u, chip_id);
        bus_.arm9().Write32(base + 0x4u, chip_id);
        bus_.arm9().Write16(base + 0x8u, header_crc);
        bus_.arm9().Write16(base + 0xAu, secure_crc);
    }
    bus_.arm9().Write16(0x027FF850u, 0x5835u); // ARM7 BIOS CRC
    bus_.arm9().Write16(0x027FFC10u, 0x5835u);
    bus_.arm9().Write32(0x027FF880u, 7u);      // boot handshake values at cart boot time
    bus_.arm9().Write32(0x027FF884u, 6u);
    bus_.arm9().Write16(0x027FFC40u, 1u);      // boot indicator: normal cartridge boot
    // POSTFLG: boot completed, on both CPUs (GBATEK: NDS games refuse to run with it at 0).
    bus_.arm9().Write8(0x04000300u, 1u);
    bus_.arm7().Write8(0x04000300u, 1u);
    bus_.arm7().Write16(0x04000504u, 0x200u);  // SOUNDBIAS: the boot menu leaves it at the 200h midpoint
    const std::vector<uint8_t>& firmware = bus_.firmware_image();
    if (firmware.size() >= 0x22u) {
        const uint32_t user_flash_address = static_cast<uint32_t>(firmware[0x20u] | (firmware[0x21u] << 8u)) * 8u;
        bus_.arm9().Write32(0x027FF868u, user_flash_address); // Wifi FLASH user settings address (fmw[20h]*8)
    }
    if (const size_t user = CurrentUserSettings(firmware)) { // current user settings copy at 27FFC80h
        for (uint32_t i = 0u; i < 0x70u; ++i) {
            bus_.arm7().Write8(0x027FFC80u + i, firmware[user + i]);
        }
    }
    if (twl) {
        // TWL software uses the top of 16 MiB RAM; NTR uses its 4 MiB mirror.
        for (uint32_t i = 0; i < 0x200; ++i) bus_.arm9().Write8(0x02FFFC00u + i, bus_.arm9().Read8(0x027FFC00u + i));
        for (uint32_t i = 0; i < 0x160; ++i) bus_.arm9().Write8(0x02FFFE00u + i, rom[i]);
        bus_.arm9().Write32(0x02FFFDF0u, bus_.arm7().Read32(0x04004008u));
        bus_.arm9().Write32(0x02FFFC24u, 0x01730004u);
        bus_.arm9().Write8(0x02FFFC28u, 3u);
        bus_.arm9().Write8(0x02FFFDFAu, 0x80u);
        bus_.arm9().Write8(0x02FFFDFBu, 1u);
        bus_.arm7().Write32(0x0380FFC4u, bus_.arm7().Read32(0x04004008u));
    }

    // The BIOS verifies a decrypted secure area's "encryObj" ID and then destroys it.
    if (header.arm9_rom_offset == kSecureAreaOffset && rom.size() >= kSecureAreaOffset + 8u &&
        std::memcmp(&rom[kSecureAreaOffset], "encryObj", 8u) == 0) {
        bus_.arm9().Write32(header.arm9_ram_address, kDestroyedSecureAreaId);
        bus_.arm9().Write32(header.arm9_ram_address + 4u, kDestroyedSecureAreaId);
    }

    // shortcut: approximate firmware stack tops (DTCM for the ARM9, ARM7 WRAM for the ARM7);
    // startup code sets its own stacks before relying on them.
    StartCpu(arm9_, header.arm9_entry_address, {kBootDtcmBase + 0x3FC0u, kBootDtcmBase + 0x3FA0u, kBootDtcmBase + 0x3EC0u});
    StartCpu(arm7_, header.arm7_entry_address, {0x0380FFDCu, 0x0380FFB0u, 0x0380FF00u});
    return true;
}

std::optional<core::TransitionEvent> Core::PollTransition() {
    std::optional<core::TransitionEvent> event = pending_transition_;
    pending_transition_.reset();
    return event;
}

bool Core::ShouldRequestFirmwareSlot2Transition() const noexcept {
    if (boot_mode_ != core::DsBootMode::DsFirmware || firmware_running_) {
        return false; // The real firmware makes its own choice.
    }
    if (!slot2_rom_loaded_ || nds_rom_loaded_) {
        return false;
    }
    if (!slot2_header_.has_value()) {
        return false;
    }
    // Some homebrew and patched ROMs may fail strict header checks, so only require header parse success.
    return true;
}


void Core::SyncState(core::StateStream& s) {
    s.Tag("DSCR");
    arm9_.SyncState(s);
    arm7_.SyncState(s);
    bus_.SyncState(s);
    if (bus_.model() == ConsoleModel::Dsi) {
        s.Tag("DTIT");
        uint64_t title = nand_title_boot_ ? nand_title_boot_->hash : 0;
        const uint64_t expected = title;
        s.Value(title);
        s.Require(title == expected); // NAND executables are not attached to the Slot-1 ROM hash.
    }
    s.Value(cpus_active_);
    s.Value(firmware_running_);
    s.Value(arm9_halted_);
    s.Value(arm7_halted_);
    s.Value(frame_counter_);
    s.Value(firmware_menu_frame_counter_);
    s.Value(cycle_balance_);
    for (const int64_t balance : cycle_balance_) { // far ahead, a CPU would run for hours before the next frame
        s.Require(balance <= int64_t{kArm7CyclesPerFrame} * bus_.io().Arm9ClockScale() && balance >= -(int64_t{1} << 40));
    }
    s.Buffer(frame_);
    if (s.loading() && s.ok() && !hd_frame_.empty()) {
        const uint32_t scale = video_scale();
        for (uint32_t y = 0; y < kScreenHeight * 2u * scale; ++y) for (uint32_t x = 0; x < kScreenWidth * scale; ++x)
            hd_frame_[y * kScreenWidth * scale + x] = frame_[(y / scale) * kScreenWidth + x / scale];
    }
    bus_.SyncBios(s, arm9_.state().r[15], arm7_.state().r[15]);
}


bool Core::SaveState(std::vector<uint8_t>& out, std::string& error) {
    if (!IsRunning() || !cpus_active_) {
        error = "No DS game is running";
        return false;
    }
    return core::StateStream::Save([this](core::StateStream& s) { SyncState(s); }, out, saves_fit_);
}


bool Core::LoadState(const std::vector<uint8_t>& data, std::string& error) {
    if (!IsRunning() || !cpus_active_) {
        error = "No DS game is running";
        return false;
    }
    // The state brings its own save chips and clock: what was saved or set last must be in the files before they go.
    Backup& card = bus_.io().card().backup();
    ingba::Backup& slot2 = bus_.slot2_backup();
    if (!FlushSave(error)) {
        error = "the game's last save is not in its file yet and would be lost (" + error + ")";
        return false;
    }
    const std::vector<uint8_t> card_before = card.data();
    const std::vector<uint8_t> slot2_before = slot2.data();
    if (!core::StateStream::Load([this](core::StateStream& s) { SyncState(s); }, data, error)) {
        return false;
    }
    saves_fit_ = core::StateStream::HasSaves(data);
    card.StateLoaded(card_before, saves_fit_);
    slot2.StateLoaded(slot2_before, saves_fit_);
    pending_transition_.reset(); // the loaded machine has not asked for one
    return true;
}

} // namespace emugbds::inds
