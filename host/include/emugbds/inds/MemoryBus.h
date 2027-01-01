#pragma once

// DS memory: BIOS and cartridge images, RAM, TCM, and the ARM9/ARM7 bus views
// that map them (GBATEK "DS Memory Maps").

#include "emugbds/arm/Bus.h"
#include "emugbds/core/RomImage.h"
#include "emugbds/core/Types.h"
#include "emugbds/inds/Cp15.h"
#include "emugbds/inds/DsiNand.h"
#include "emugbds/inds/DsiSdCard.h"
#include "emugbds/inds/ConsoleModel.h"
#include "emugbds/inds/Engine2d.h"
#include "emugbds/inds/Gpu3d.h"
#include "emugbds/inds/Io.h"
#include "emugbds/inds/SlideController.h"
#include "emugbds/inds/VideoMemory.h"
#include "emugbds/ingba/Backup.h"
#include "emugbds/ingba/SolarSensor.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

// I/O ports and memory regions that are not emulated yet, counted per address
// (I/O) or per 64 KiB block (memory) so bring-up reports show what a game needs.
struct AccessLog {
    // Past this many distinct keys (a runaway program touching everything), new
    // keys are counted under kOverflowKey so the log stays small.
    static constexpr size_t kMaxKeys = 4096u;
    static constexpr uint32_t kOverflowKey = 0xFFFFFFFFu;

    std::map<uint32_t, uint64_t> reads;
    std::map<uint32_t, uint64_t> writes;

    static void Count(std::map<uint32_t, uint64_t>& counts, uint32_t key) {
        const auto it = counts.find(key);
        if (it != counts.end()) {
            ++it->second;
        } else {
            ++counts[counts.size() < kMaxKeys ? key : kOverflowKey];
        }
    }
};

class MemoryBus {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    // Which BIOS files the machine needs; last in a state.
    void SyncBios(core::StateStream& s, uint32_t pc9, uint32_t pc7);
    static constexpr uint32_t kMainRamBase = 0x02000000u;
    static constexpr uint32_t kMainRamSize = 0x00400000u;
    static constexpr uint32_t kSharedWramSize = 0x00008000u;
    static constexpr uint32_t kArm7WramSize = 0x00010000u;
    static constexpr uint32_t kSlot2Base = 0x08000000u;
    static constexpr uint32_t kSlot2RamRegion = 0x0Au; // A000000h-AFFFFFFh
    static constexpr uint32_t kArm9BiosBase = 0xFFFF0000u;
    static constexpr uint32_t kArm9BiosRegionSize = 0x8000u;

    static constexpr uint32_t kMaxDsiBiosSize = 0x10000u;
    static constexpr uint32_t kDsiMainRamSize = 0x01000000u;
    explicit MemoryBus(ConsoleModel model = ConsoleModel::Ds);
    ConsoleModel model() const noexcept { return model_; }
    // Called by DSi SCFG/MBK writes; these rebuild both CPU views together.
    void SetDsiRamMode(uint32_t mode);
    void SetDsiWramEnabled(bool enabled);
    uint32_t ReadDsiMemoryControl(int cpu, uint32_t address) const;
    void WriteDsiMemoryControl(int cpu, uint32_t address, uint32_t value, uint32_t mask);
    // The bus views refer back to this object.
    MemoryBus(const MemoryBus&) = delete;
    MemoryBus& operator=(const MemoryBus&) = delete;

    bool LoadBios7(const std::filesystem::path& bios_path, std::string& error);
    bool LoadBios9(const std::filesystem::path& bios_path, std::string& error);
    bool ConfigureDsiSd(bool enabled, const std::filesystem::path& path, std::string& error, bool write_back = false);
    DsiSdCard* dsi_sd() noexcept { return dsi_ ? &dsi_->sd : nullptr; }
    void ConfigureDldi(bool enabled, std::filesystem::path path, bool write_back);
    bool FlushSd(std::string& error);
    bool dldi_patched() const noexcept { return dldi_sd_ != nullptr; }
    bool HandleDldiSwi(uint32_t pc, std::array<uint32_t, 16>& registers);
    bool LoadDsiNand(const std::filesystem::path& path, std::string& error);
    DsiNand* dsi_nand() noexcept { return dsi_ ? &dsi_->nand : nullptr; }
    const DsiNand* dsi_nand() const noexcept { return dsi_ ? &dsi_->nand : nullptr; }
    bool LoadFirmware(const std::filesystem::path& firmware_path, std::string& error);
    void LoadDefaultFirmware();
    bool LoadNdsRom(const std::filesystem::path& rom_path, std::string& error);
    bool LoadSlot2Rom(const std::filesystem::path& rom_path, std::string& error);
    void ClearNdsRom();
    void ClearSlot2Rom();

    // SCFG_ROM switches to a separate NTR ROM, not another page of the TWL
    // dump. Use our existing NTR BIOS replacement when that ROM is selected.
    bool HasBios7() const noexcept { return use_bios7_ && !bios7_.empty() && (!dsi_ || !(dsi_->rom & 0x200u)); }
    bool HasBios9() const noexcept { return use_bios9_ && !bios9_.empty() && (!dsi_ || !(dsi_->rom & 2u)); }
    bool HasBlankDsiStage1() const noexcept;
    bool HasFirmware() const noexcept { return has_real_firmware_; }
    bool HasNdsRom() const noexcept { return !nds_rom_.empty(); }
    bool HasSlot2Rom() const noexcept { return !slot2_rom_.empty() && Slot2CartridgeVisible(); }
    void SetSlot2Accessory(core::Slot2Accessory accessory);
    core::Slot2Accessory slot2_accessory() const noexcept {
        if (dsi_) return core::Slot2Accessory::None;
        return slot2_accessory_ == core::Slot2Accessory::Auto
            ? (slot2_rom_.empty() ? core::Slot2Accessory::RumblePak : core::Slot2Accessory::None) : slot2_accessory_;
    }
    bool rumble_active() const noexcept {
        return (slot2_accessory() == core::Slot2Accessory::RumblePak && rumble_frames_ != 0) ||
            (slot2_accessory() == core::Slot2Accessory::Slide && slide_.rumble_active());
    }
    void AdvanceSlot2Rumble() noexcept { if (rumble_frames_) --rumble_frames_; }
    void SetSlot2GuitarFrets(uint8_t frets) noexcept { guitar_frets_ = frets & 0x0Fu; }
    void SetSlot2Paddle(uint16_t pos) noexcept { paddle_pos_ = pos & 0x0FFFu; }
    uint16_t slot2_paddle() const noexcept { return paddle_pos_; }
    void AddSlot2SlideMotion(int x, int y) noexcept { slide_.Move(x, y); }
    void SetSlot2Motion(int x, int y) noexcept { slot2_motion_x_ = x; slot2_motion_y_ = y; }
    // The 13 keys of the Easy Piano, bit 0 = the low C up to bit 12 = the high C.
    void SetSlot2PianoKeys(uint16_t keys) noexcept { piano_keys_ = keys & 0x1FFFu; }
    // A Boktai cartridge in Slot-2 (game codes with U, as in ingba::MemoryBus) brings its light sensor.
    bool HasSolarSensor() const noexcept { return Slot2CartridgeVisible() && slot2_rom_.size() > 0xACu && slot2_rom_[0xACu] == 'U'; }
    void SetSunlight(uint32_t percent) noexcept { solar_.set_sunlight(percent); }
    bool Slot2CartridgeVisible() const noexcept {
        return !dsi_ && (slot2_accessory_ == core::Slot2Accessory::Auto || slot2_accessory_ == core::Slot2Accessory::None);
    }
    const core::RomImage& nds_rom() const noexcept { return nds_rom_; }
    // The Slot-2 GBA cartridge's save chip (SRAM/FLASH at 0A000000h), saved to <gba rom>.sav.
    ingba::Backup& slot2_backup() noexcept { return slot2_backup_; }
    const ingba::Backup& slot2_backup() const noexcept { return slot2_backup_; }
    // The firmware flash contents; SPI writes change this copy, never the dump. Settings the firmware
    // saves (user name, birthday, language, touch calibration...) persist in <firmware>.sav, which
    // LoadFirmware prefers over the dump when it exists.
    std::vector<uint8_t>& firmware_image() noexcept { return firmware_; }
    const std::vector<uint8_t>& firmware_image() const noexcept { return firmware_; }
    const std::vector<uint8_t>& bios7_image() const noexcept { return bios7_; }
    const std::vector<uint8_t>& bios9_image() const noexcept { return bios9_; }
    const std::filesystem::path& firmware_save_path() const noexcept { return firmware_save_path_; }
    // From now on firmware writes and the clock stay in memory; <firmware>.sav and .rtc are left as they are.
    void DetachFirmwareSave() noexcept {
        firmware_save_path_.clear();
        io_.rtc().clock().DetachFile();
    }

    // Clears RAM and TCM and restores power-on I/O, WRAMCNT, and CP15; loaded images stay.
    void ResetMemory(bool warm = false);
    // Shared WRAM split (0 = all ARM9 ... 3 = all ARM7), as set by WRAMCNT.
    uint8_t wramcnt() const noexcept { return wramcnt_; }
    void set_wramcnt(uint8_t value) noexcept {
        const uint8_t next = static_cast<uint8_t>(value & 3u);
        if (next != wramcnt_) {
            wramcnt_ = next;
            RefreshWramPages();
        }
    }
    // DMA accesses: same maps as the CPUs, but they cannot reach the ARM9's TCM.
    uint32_t DmaRead(bool arm9, uint32_t address, uint32_t size) { return Read(arm9, address, size, false); }
    void DmaWrite(bool arm9, uint32_t address, uint32_t value, uint32_t size) { Write(arm9, address, value, size, false); }

    // The ARM9's CP15 lives here because its TCM settings decide the ARM9 memory map.
    Cp15& cp15() noexcept { return cp15_; }
    // Rebuilds the CPUs' access cost tables and TCM windows; call after CP15 cache or TCM settings change.
    void RefreshCpuMaps();
    void BeginMainRamSlice(bool arm7_finishing_access) noexcept {
        arm7_main_ram_accessed_ = arm7_finishing_access && arm7_main_ram_accessed_;
    }
    // ARM7 runs on the same host thread and cannot start an access during the ARM9 slice.
    bool arm7_used_main_ram() const noexcept { return arm7_main_ram_accessed_; }
    bool Arm9MainRamCodeBlocked(uint32_t pc) const noexcept;
    const Cp15& cp15() const noexcept { return cp15_; }
    VideoMemory& video() noexcept { return video_; }
    Gpu3d& gpu3d() noexcept { return gpu3d_; }
    const Gpu3d& gpu3d() const noexcept { return gpu3d_; }
    const VideoMemory& video() const noexcept { return video_; }
    Engine2d& engine(int index) noexcept { return engines_[index]; }
    Io& io() noexcept { return io_; }
    const Io& io() const noexcept { return io_; }
    arm::IBus& arm9() noexcept { return arm9_view_; }
    arm::IBus& arm7() noexcept { return arm7_view_; }
    const AccessLog& arm9_unmapped() const noexcept { return arm9_unmapped_; }
    const AccessLog& arm7_unmapped() const noexcept { return arm7_unmapped_; }
    // Debug: a byte as `arm9`'s DMA sees it (no TCM). Only memory regions are safe; I/O reads may have side effects.
    uint8_t DebugRead8(bool arm9, uint32_t address) const { return static_cast<uint8_t>(Read(arm9, address, 1u, false)); }
    // Debug: the memory behind an address, without the TCMs. Null for I/O and where nothing is mapped, and
    // unlike DebugRead8 it leaves no trace, not even in the logs above.
    const uint8_t* DebugPeek(bool arm9, uint32_t address) const {
        auto& self = const_cast<MemoryBus&>(*this); // only looks up the pointer
        return arm9 ? self.Arm9Pointer(address, false, false) : self.Arm7Pointer(address, false);
    }

private:
    class View final : public arm::IBus {
    public:
        View(MemoryBus& memory, bool arm9) noexcept : memory_(memory), arm9_(arm9) {}
        uint8_t Read8(uint32_t address) const override { return DirectRead<uint8_t>(address); }
        uint16_t Read16(uint32_t address) const override { return DirectRead<uint16_t>(address); }
        uint32_t Read32(uint32_t address) const override { return DirectRead<uint32_t>(address); }
        void Write8(uint32_t address, uint8_t value) override { DirectWrite(address, value); }
        void Write16(uint32_t address, uint16_t value) override { DirectWrite(address, value); }
        void Write32(uint32_t address, uint32_t value) override { DirectWrite(address, value); }
        uint32_t AccessCycles(uint32_t address, uint32_t width, bool sequential, bool code) const override {
            return memory_.AccessCycles(arm9_, address, width, sequential, code);
        }
        const arm::AccessTimes* access_times() const override {
            return arm9_ ? &memory_.arm9_times_ : &memory_.arm7_times_;
        }
        const arm::FastMemory* fast_memory() const override {
            return arm9_ ? &memory_.arm9_fast_ : &memory_.arm7_fast_;
        }

    private:
        // Plain memory straight from its backing store; the rest through the full decode.
        template <typename T>
        T DirectRead(uint32_t address) const {
            const uint8_t* bytes = memory_.DirectPointer(arm9_, address, false);
            if (bytes == nullptr || (address & (sizeof(T) - 1u)) != 0u) {
                return static_cast<T>(memory_.Read(arm9_, address, sizeof(T)));
            }
            T value;
            std::memcpy(&value, bytes, sizeof(T)); // little-endian host
            return value;
        }
        template <typename T>
        void DirectWrite(uint32_t address, T value) {
            uint8_t* bytes = memory_.DirectPointer(arm9_, address, true);
            if (bytes == nullptr || (address & (sizeof(T) - 1u)) != 0u) {
                memory_.Write(arm9_, address, value, sizeof(T));
                return;
            }
            std::memcpy(bytes, &value, sizeof(T));
        }

        MemoryBus& memory_;
        bool arm9_;
    };

    // A plain-memory region for DirectPointer: [start, start + size) maps to base[(address - start) & mask].
    struct DirectRegion {
        uint8_t* base = nullptr;
        uint32_t start = 0;
        uint32_t size = 0;
        uint32_t mask = 0;
        bool writable = false;
    };
    // The ARM9's TCMs as Arm9Pointer sees them (a TCM in load mode only takes writes).
    struct TcmWindows {
        uint64_t itcm_read_end = 0; // [0, end)
        uint64_t itcm_write_end = 0;
        uint32_t dtcm_base = 0;
        uint64_t dtcm_read_size = 0;
        uint64_t dtcm_write_size = 0;
        uint32_t revision = ~0u; // Cp15::map_revision these were built from
    };

    // Arm9Pointer/Arm7Pointer for the plain memory CPUs use most (TCM, main RAM, ARM7 WRAM, BIOS);
    // nullptr means the address needs the full decode.
    uint8_t* DirectPointer(bool arm9, uint32_t address, bool write) noexcept {
        if (arm9) {
            if (cp15_.map_revision() != tcm_.revision) {
                RefreshCpuMaps(); // CP15 was written directly (tests, debug), not through the core
            }
            if (address < (write ? tcm_.itcm_write_end : tcm_.itcm_read_end)) {
                return &itcm_[address & (Cp15::kItcmPhysicalSize - 1u)];
            }
            if (static_cast<uint32_t>(address - tcm_.dtcm_base) < (write ? tcm_.dtcm_write_size : tcm_.dtcm_read_size)) {
                return &dtcm_[(address - tcm_.dtcm_base) & (Cp15::kDtcmPhysicalSize - 1u)];
            }
        }
        const DirectRegion& region = direct_[arm9 ? 0 : 1][address >> 24u];
        if (address - region.start >= region.size || (write && !region.writable)) {
            return nullptr;
        }
        return region.base + ((address - region.start) & region.mask);
    }
    // Points the direct regions at the backing stores; call after a BIOS is loaded.
    void RefreshDirectRegions();
    void RefreshArm9Pages();
    void RefreshArm7Pages();
    void RefreshWramPages();
    // Returns true for a selected new-WRAM window, even for an unallocated slot.
    bool DsiWramPointer(int cpu, uint32_t address, uint8_t*& out);
    void OverlayDsiWramPages(int cpu);

    uint32_t Read(bool arm9, uint32_t address, uint32_t size, bool use_tcm = true) const;
    // GBATEK "DS Memory Timings", in the CPU's own clock: ARM7 cycles, or ARM9 cycles (twice the bus clock).
    uint32_t AccessCycles(bool arm9, uint32_t address, uint32_t width, bool sequential, bool code) const;
    // AccessCycles outside the TCMs, by address bits 24-31.
    uint32_t RegionCycles(bool arm9, uint32_t region, bool wide, bool sequential, bool code) const;
    void Write(bool arm9, uint32_t address, uint32_t value, uint32_t size, bool use_tcm = true);
    // GBATEK "GBA Cart I/O Port (GPIO)", at 80000C4h-80000C9h over the ROM. Readable only once the game asks for it.
    // shortcut: only the solar sensor is on it; the Boktai clock chip's SIO reads low, add it if a DS game reads that clock.
    static bool InSlot2Gpio(uint32_t address) noexcept { return address - 0x080000C4u < 6u; }
    bool Slot2GpioReadable() const noexcept { return (slot2_gpio_[2] & 1u) != 0u && HasSolarSensor(); }
    uint8_t ReadSlot2Gpio(uint32_t address) const noexcept;
    void WriteSlot2Gpio(uint32_t address, uint16_t value) noexcept;
    void ResetSlot2Gpio() noexcept;
    // Backing storage for an address, or nullptr for I/O and unmapped space.
    uint8_t* Arm9Pointer(uint32_t address, bool write, bool use_tcm);
    uint8_t* Arm7Pointer(uint32_t address, bool write);

    ConsoleModel model_ = ConsoleModel::Ds;
    uint32_t main_ram_mask_ = kMainRamSize - 1u;
    struct DsiMemory {
        DsiNand nand;
        DsiSdCard sd;
        std::vector<uint8_t> wram = std::vector<uint8_t>(0xC0000u, 0u);
        std::array<uint32_t, 5> slots{};
        std::array<std::array<uint32_t, 3>, 2> windows{};
        uint32_t protect = 0;
        uint32_t rom = 0;
        bool wram_enabled = true;
    };
    std::unique_ptr<DsiMemory> dsi_;
    std::vector<uint8_t> bios7_;
    std::vector<uint8_t> bios9_;
    // Off after loading a state that ran in the built-in BIOS, until the next reset.
    bool use_bios7_ = true;
    bool use_bios9_ = true;
    std::vector<uint8_t> firmware_;
    bool has_real_firmware_ = false;
    std::filesystem::path firmware_save_path_;
    std::vector<uint8_t> main_ram_;
    std::vector<uint8_t> shared_wram_;
    std::vector<uint8_t> arm7_wram_;
    std::vector<uint8_t> itcm_;
    std::vector<uint8_t> dtcm_;
    core::RomImage nds_rom_;
    bool dldi_enabled_ = false;
    bool dldi_write_back_ = false;
    std::filesystem::path dldi_image_;
    std::unique_ptr<DsiSdCard> dldi_sd_;
    core::Slot2Accessory slot2_accessory_ = core::Slot2Accessory::None;
    bool slot2_ram_unlocked_ = false;
    bool rumble_latch_ = false;
    uint8_t rumble_frames_ = 0;
    uint8_t guitar_frets_ = 0;
    uint16_t paddle_pos_ = 0x0800u;
    SlideController slide_;
    int slot2_motion_x_ = 0;
    int slot2_motion_y_ = 0;
    std::vector<uint8_t> slot2_ram_;
    core::RomImage slot2_rom_;
    ingba::Backup slot2_backup_;
    uint16_t piano_keys_ = 0;
    ingba::SolarSensor solar_{};
    std::array<uint8_t, 3> slot2_gpio_{}; // data, direction, control
    uint8_t wramcnt_ = 3u;
    Cp15 cp15_{};
    arm::AccessTimes arm9_times_{};
    arm::AccessTimes arm7_times_{};
    bool arm7_main_ram_accessed_ = false;
    std::vector<const uint8_t*> arm9_read_pages_;
    std::vector<uint8_t*> arm9_write_pages_;
    std::vector<const uint8_t*> arm7_read_pages_;
    std::vector<uint8_t*> arm7_write_pages_;
    arm::FastMemory arm9_fast_{};
    arm::FastMemory arm7_fast_{};
    TcmWindows tcm_{};
    std::array<std::array<DirectRegion, 256>, 2> direct_{}; // ARM9, ARM7; by address bits 24-31
    VideoMemory video_{};
    Gpu3d gpu3d_{video_};
    std::array<Engine2d, 2> engines_{Engine2d{video_, 0, &gpu3d_}, Engine2d{video_, 1, nullptr}};
    Io io_{*this};
    View arm9_view_{*this, true};
    View arm7_view_{*this, false};
    mutable AccessLog arm9_unmapped_;
    mutable AccessLog arm7_unmapped_;
};

} // namespace emugbds::inds
