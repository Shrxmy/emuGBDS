#pragma once

#include "emugbds/core/SaveFile.h"
#include "emugbds/core/SettableClock.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace emugbds::core { class StateStream; }
namespace emugbds::ingb {

struct GbCartridgeHeaderInfo {
    std::string title;
    uint8_t cgb_flag = 0, sgb_flag = 0, cartridge_type = 0;
    uint8_t rom_size_code = 0, ram_size_code = 0, header_checksum = 0;
    size_t rom_size = 0, ram_size = 0;
    bool header_checksum_valid = false, battery = false, rtc = false, rumble = false;
    bool sgb = false; // may use the Super Game Boy's functions
};

bool InspectGbCartridgeHeader(const std::vector<uint8_t>& rom, GbCartridgeHeaderInfo& info, std::string& error);

class Cartridge {
public:
    bool Load(const std::vector<uint8_t>& rom, std::string& error);
    bool Load(const std::filesystem::path& path, std::string& error);
    bool LoadBattery(const std::filesystem::path& path, std::string& error);
    void Reset() noexcept;
    uint8_t Read8(uint16_t address) const noexcept;
    void Write8(uint16_t address, uint8_t value);
    bool Flush(std::string& error);
    void DetachFile() noexcept { file_.Detach(); clock_.DetachFile(); rtc_path_.clear(); }
    const core::BatteryFile& file() const noexcept { return file_; }
    const GbCartridgeHeaderInfo& header() const noexcept { return header_; }
    const std::vector<uint8_t>& ram() const noexcept { return ram_; }
    std::vector<uint8_t> SaveBytes() const;
    static bool ValidSaveSize(bool rtc, size_t ram_size, size_t file_size) noexcept;
    bool rumble_active() const noexcept { return rumble_active_; }
    void SyncState(core::StateStream& s);

private:
    enum class Mapper : uint8_t { Rom, Mbc1, Mbc2, Mbc3, Mbc5 };
    size_t RamOffset(uint16_t address) const noexcept;
    std::array<uint8_t, 5> RtcRegisters() const noexcept;
    void LoadRtcFooter(const uint8_t* data, size_t size) noexcept;
    void WriteRtc(uint8_t value);
    void SetRtcSeconds(int64_t seconds) noexcept;
    GbCartridgeHeaderInfo header_;
    std::vector<uint8_t> rom_, ram_;
    core::BatteryFile file_;
    Mapper mapper_ = Mapper::Rom;
    uint16_t rom_bank_ = 1;
    uint8_t upper_bank_ = 0, mode_ = 0, latch_write_ = 0xFF, rtc_footer_bytes_ = 0;
    mutable uint8_t rtc_control_ = 0;
    std::array<uint8_t, 5> rtc_latched_{};
    core::SettableClock clock_;
    std::filesystem::path rtc_path_;
    int64_t halted_seconds_ = 0;
    bool rtc_latched_valid_ = false, rumble_active_ = false;
    bool ram_enabled_ = false;
};

} // namespace emugbds::ingb
