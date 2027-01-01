#pragma once

#include "emugbds/arm/ArmCpu.h"
#include "emugbds/core/Types.h"
#include "emugbds/gba/GbaCartridgeHeader.h"
#include "emugbds/inds/MemoryBus.h"
#include "emugbds/inds/UdpWifiLink.h"
#include "emugbds/inds/WfcAccessPoint.h"
#include "emugbds/nds/NdsCartridgeHeader.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>
#include <string>

namespace emugbds::core {
class StateStream;
}

namespace emugbds::inds {

class Core {
public:
    // Saves or loads this part of a save state (see core/StateStream.h).
    void SyncState(core::StateStream& s);
    // Save states: the whole machine except cartridge save memory, which stays as it is on disk.
    // A failed load leaves the machine unchanged.
    bool SaveState(std::vector<uint8_t>& out, std::string& error);
    bool LoadState(const std::vector<uint8_t>& data, std::string& error);
    explicit Core(ConsoleModel model = ConsoleModel::Ds) : bus_(model) { bus_.io().AttachCpus(arm9_, arm7_); }
    // The CPUs are bound to this object's buses and hosts.
    Core(const Core&) = delete;
    Core& operator=(const Core&) = delete;

    bool Configure(
        const std::optional<std::filesystem::path>& nds_bios7_path,
        const std::optional<std::filesystem::path>& nds_bios9_path,
        const std::optional<std::filesystem::path>& nds_firmware_path,
        core::DsBootMode boot_mode,
        bool trace_transition,
        std::string& error);
    bool Initialize(std::string& error);
    bool ConfigureDsiSd(bool enabled, const std::filesystem::path& path, std::string& error, bool write_back = false) { return bus_.ConfigureDsiSd(enabled, path, error, write_back); }
    void ConfigureDldi(bool enabled, std::filesystem::path path, bool write_back) { bus_.ConfigureDldi(enabled, std::move(path), write_back); }
    bool FlushDsiSd(std::string& error) { return bus_.FlushSd(error); }
    bool LoadDsiNand(const std::filesystem::path& path, std::string& error) { return bus_.LoadDsiNand(path, error); }
    // Explicit executable direct boot; does not execute or replace firmware bootloaders.
    bool LoadNandTitle(const std::string& path, std::string& error);
    bool BootDsiMenuDirect(std::string& error) { return LoadNandTitle({}, error); }
    const std::string& nand_title_path() const noexcept;
    // Empty for the Home Menu, Slot-1 games, and sessions without a running NAND title.
    std::optional<uint64_t> active_nand_title_id() const noexcept;
    bool LoadPrimaryRom(const std::filesystem::path& rom_path, std::string& error);
    bool LoadSlot2Rom(const std::filesystem::path& rom_path, std::string& error);
    bool RunFrame(std::string& error);
    bool Reset(std::string& error);
    bool IsRunning() const noexcept { return initialized_ && running_; }
    std::optional<core::TransitionEvent> PollTransition();

    const arm::CpuState& arm9() const noexcept { return arm9_.state(); }
    const arm::CpuState& arm7() const noexcept { return arm7_.state(); }
    const arm::ArmCpu& arm9_cpu() const noexcept { return arm9_; }
    const arm::ArmCpu& arm7_cpu() const noexcept { return arm7_; }
    const MemoryBus& memory() const noexcept { return bus_; }
    bool arm9_halted() const noexcept { return arm9_halted_; }
    bool arm7_halted() const noexcept { return arm7_halted_; }
    void SetVideoOptions(int scale, bool texture_filter, bool widescreen = false);
    void SetTextureHooks(TextureLoader loader, TextureDumper dumper) { bus_.gpu3d().SetTextureHooks(std::move(loader), std::move(dumper)); }
    void SetSlot2Accessory(core::Slot2Accessory accessory) noexcept { bus_.SetSlot2Accessory(accessory); }
    void SetSlot2GuitarFrets(uint8_t frets) noexcept { bus_.SetSlot2GuitarFrets(frets); }
    void SetSlot2Paddle(uint16_t pos) noexcept { bus_.SetSlot2Paddle(pos); }
    void AddSlot2SlideMotion(int x, int y) noexcept { bus_.AddSlot2SlideMotion(x, y); }
    void SetSlot2Motion(int x, int y) noexcept { bus_.SetSlot2Motion(x, y); }
    void SetSlot2PianoKeys(uint16_t keys) noexcept { bus_.SetSlot2PianoKeys(keys); }
    void SetSunlight(uint32_t percent) noexcept { bus_.SetSunlight(percent); } // for a Boktai cartridge in Slot-2
    void SetDsiCameraFrame(const uint32_t* abgr_256x192) {
        if (DsiCamera* cam = bus_.io().dsi_camera()) cam->SetExternalFrame(abgr_256x192);
    }
    uint32_t video_scale() const noexcept { return bus_.gpu3d().scale(); }
    uint64_t frame_counter() const noexcept { return frame_counter_; }
    // Both screens, top above bottom, as ABGR8888 (256 x 384).
    static constexpr uint32_t kScreenWidth = 256u;
    static constexpr uint32_t kScreenHeight = 192u;
    const uint32_t* frame_pixels() const noexcept { return hd_frame_.empty() ? frame_.data() : hd_frame_.data(); }
    // Interleaved stereo samples at Sound::kSampleRate produced by the last RunFrame.
    const std::vector<int16_t>& audio_samples() const noexcept { return bus_.io().sound().samples(); }
    // Input: held buttons as input::GbaKey bits (X in bit 10, Y in 11), and the pen on the
    // bottom screen in pixels; the touchscreen reports it through the firmware's calibration.
    void SetKeys(uint32_t held) noexcept { bus_.io().SetKeys(held); }
    void SetTouch(bool down, uint32_t x, uint32_t y);
    // Folds the console shut; games usually go to sleep then, and wake when it is opened.
    void SetLidClosed(bool closed) noexcept { bus_.io().SetLidClosed(closed); }
    bool lid_closed() const noexcept { return bus_.io().lid_closed(); }
    bool sleeping() const noexcept { return bus_.io().sleeping(); }
    // Microphone: hold `blow` to blow into it, or feed PC microphone samples (signed 16-bit, mono).
    void SetMicrophoneBlow(bool blow) noexcept { bus_.io().spi().SetMicrophoneBlow(blow); }
    void PushMicrophoneSamples(const int16_t* samples, size_t count) { bus_.io().spi().PushMicrophoneSamples(samples, count); }
    // Boot the DS menu even with a Slot-1 card loaded (it needs the BIOS and firmware); takes effect
    // at the next Reset or ROM load.
    void set_menu_boot(bool enabled) noexcept { menu_boot_ = enabled; }
    // Wifi to and from other emulator windows (see UdpWifiLink, also for the addresses and the player); off = alone.
    void EnableLocalWireless(bool enabled, const std::string& peer_ips = {}, int player = 0);
    void EnableWfc(bool enabled, const std::string& dns = {});
    // The Slot-1 card's save stays in memory and is never written; set before loading the ROM.
    void set_save_in_memory(bool enabled) noexcept { save_in_memory_ = enabled; }
    // The firmware / Slot-2 saves stay in memory and are never written; set before Configure / LoadSlot2Rom.
    void set_firmware_save_in_memory(bool enabled) noexcept {
        firmware_save_in_memory_ = enabled;
        if (enabled) {
            bus_.DetachFirmwareSave();
        }
    }
    void set_slot2_save_in_memory(bool enabled) noexcept {
        slot2_save_in_memory_ = enabled;
        if (enabled) {
            bus_.slot2_backup().DetachFile();
        }
    }
    // Writes the cartridge save file now if it changed (also done after writes settle).
    bool FlushSave(std::string& error);
    bool FirmwareUnsaved() const noexcept; // DS settings changed since the last flush
    // Debug: layers engine 0 (A) or 1 (B) leaves out; see Engine2d::set_hidden_layers.
    void SetHiddenLayers(int engine, uint8_t mask) noexcept { bus_.engine(engine).set_hidden_layers(mask); }
    // The next frames' pictures will not be shown: frame_pixels keeps the last one drawn. See Engine2d::set_unseen.
    void SetUnseen(bool unseen) noexcept {
        bus_.engine(0).set_unseen(unseen);
        bus_.engine(1).set_unseen(unseen);
    }
    std::optional<nds::NdsCartridgeHeaderInfo> nds_header() const noexcept { return nds_header_; }
    std::optional<gba::GbaCartridgeHeaderInfo> slot2_header() const noexcept { return slot2_header_; }

private:
    bool ResetSystem(std::string& error, bool warm);
    bool HandleDsiReset(std::string& error);
    // Each CPU's system hooks: BIOS SWI vectors, and CP15 on the ARM9.
    class CpuHost final : public arm::ICpuHost {
    public:
        CpuHost(Core& core, bool arm9) noexcept : core_(core), arm9_(arm9) {}
        bool OnSoftwareInterrupt(uint8_t swi_imm, uint32_t next_pc, bool from_thumb, std::string& error) override;
        bool OnCoprocessorRead(uint32_t coprocessor, uint32_t opcode1, uint32_t crn, uint32_t crm,
                               uint32_t opcode2, uint32_t& value) override;
        bool OnCoprocessorWrite(uint32_t coprocessor, uint32_t opcode1, uint32_t crn, uint32_t crm,
                                uint32_t opcode2, uint32_t value) override;

    private:
        Core& core_;
        bool arm9_;
    };

    bool DirectBoot(std::string& error);
    bool DirectBootBinary(const core::RomImage& rom, const nds::NdsCartridgeHeaderInfo& header,
                          bool nand_title, std::string& error);
    bool DirectBootTwlTitle(std::string& error);
    bool HleDsiStage1(std::string& error);
    // Runs the CPU for `cycles` of its own clock unless it halts; IRQs are taken between instructions.
    template <int Index>
    bool RunCpu(arm::ArmCpu& cpu, uint32_t cycles, std::string& error);
    bool Idle(int cpu) const noexcept; // halted, with nothing due that wakes it
    uint32_t IdleSlice() const noexcept;
    uint32_t NextSlice(bool idle) const noexcept;
    // Raises the LCD line-start and H-Blank events in (from, to] (frame-relative ARM7 cycles).
    void AdvanceLcd(uint32_t from, uint32_t to);
    bool ShouldRequestFirmwareSlot2Transition() const noexcept;
    // Renders visible line `line` of both engines into the screen POWCNT1 routes each to.
    void RenderLine(uint32_t line);
    void DumpFrameIfRequested() const;
    void FlushSaveWhenIdle();
    void UpdateInfraredLink();

    // Allocated only when explicitly selecting a NAND title. DS allocates nothing extra.
    struct NandTitleBoot { std::string path; uint64_t hash = 0; uint64_t id = 0; };
    std::unique_ptr<NandTitleBoot> nand_title_boot_;
    MemoryBus bus_{};
    std::unique_ptr<UdpWifiLink> wifi_link_; // after bus_: the wifi model points at it
    std::unique_ptr<WfcAccessPoint> wfc_link_; // takes precedence on the DS radio when enabled
    std::string peer_ips_; // for both links
    int player_ = 0;
    std::unique_ptr<UdpWifiLink> ir_link_;   // open while a card with an infrared port is in and local wireless is on
    CpuHost arm9_host_{*this, true};
    CpuHost arm7_host_{*this, false};
    arm::ArmCpu arm9_{bus_.arm9(), arm9_host_, arm::ArmArchitecture::V5TE};
    arm::ArmCpu arm7_{bus_.arm7(), arm7_host_, arm::ArmArchitecture::V4T};
    std::optional<nds::NdsCartridgeHeaderInfo> nds_header_;
    std::optional<gba::GbaCartridgeHeaderInfo> slot2_header_;
    std::optional<core::TransitionEvent> pending_transition_;

    bool initialized_ = false;
    bool configured_ = false;
    bool running_ = false;
    bool trace_transition_ = false;
    bool nds_rom_loaded_ = false;
    bool slot2_rom_loaded_ = false;
    bool cpus_active_ = false;      // A direct-booted cartridge or the real firmware is running.
    bool firmware_running_ = false; // Real BIOS/firmware boot (otherwise ds-firmware simulates the Slot-2 pick)
    bool arm9_halted_ = false;
    bool arm7_halted_ = false;
    core::DsBootMode boot_mode_ = core::DsBootMode::Auto;
    bool menu_boot_ = false;
    uint64_t frame_counter_ = 0;
    bool saves_fit_ = true; // the save chips belong to this moment of the game (see StateStream::HasSaves)
    uint64_t firmware_menu_frame_counter_ = 0;
    std::array<int64_t, 2> cycle_balance_{}; // ARM9/ARM7 cycles left in (or overdrawn from) the slice
    uint64_t save_revision_ = 0;
    bool save_in_memory_ = false;
    bool firmware_save_in_memory_ = false;
    bool slot2_save_in_memory_ = false;
    uint64_t firmware_flushed_revision_ = 0; // SPI firmware revision last written to <firmware>.sav
    uint32_t save_idle_frames_ = 0;
    std::vector<uint32_t> hd_frame_;
    std::vector<uint32_t> frame_ = std::vector<uint32_t>(kScreenWidth * kScreenHeight * 2u, 0xFF000000u);
};

} // namespace emugbds::inds
