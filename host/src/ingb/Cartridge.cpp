#include "emugbds/ingb/Cartridge.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/core/ConsoleClock.h"
#include <algorithm>
#include <fstream>

namespace emugbds::ingb {

bool InspectGbCartridgeHeader(const std::vector<uint8_t>& rom, GbCartridgeHeaderInfo& info, std::string& error) {
    info = {};
    if (rom.size() < 0x150) { error = "GB cartridge header is truncated"; return false; }
    info.cgb_flag = rom[0x143]; info.sgb_flag = rom[0x146];
    info.sgb = info.sgb_flag == 0x03 && rom[0x14B] == 0x33;
    info.cartridge_type = rom[0x147]; info.rom_size_code = rom[0x148];
    info.ram_size_code = rom[0x149]; info.header_checksum = rom[0x14D];
    const size_t title_end = (info.cgb_flag & 0x80) != 0 ? 0x13F : 0x144;
    for (size_t i = 0x134; i < title_end && rom[i] != 0; ++i) { info.title += static_cast<char>(rom[i]); }
    uint8_t checksum = 0;
    for (size_t i = 0x134; i <= 0x14C; ++i) { checksum = static_cast<uint8_t>(checksum - rom[i] - 1); }
    info.header_checksum_valid = checksum == info.header_checksum;
    if (info.rom_size_code <= 8) { info.rom_size = size_t{0x8000} << info.rom_size_code; }
    else if (info.rom_size_code >= 0x52 && info.rom_size_code <= 0x54) {
        constexpr size_t banks[] = {72, 80, 96};
        info.rom_size = banks[info.rom_size_code - 0x52] * 0x4000;
    }
    constexpr size_t ram_sizes[] = {0, 0x800, 0x2000, 0x8000, 0x20000, 0x10000};
    if (info.ram_size_code < 6) { info.ram_size = ram_sizes[info.ram_size_code]; }
    switch (info.cartridge_type) {
    case 0x03: case 0x06: case 0x09: case 0x0D: case 0x0F: case 0x10:
    case 0x13: case 0x1B: case 0x1E: case 0x22: case 0xFF: info.battery = true; break;
    default: break;
    }
    info.rtc = info.cartridge_type == 0x0F || info.cartridge_type == 0x10;
    info.rumble = (info.cartridge_type >= 0x1C && info.cartridge_type <= 0x1E) || info.cartridge_type == 0x22;
    return true;
}

bool Cartridge::Load(const std::vector<uint8_t>& rom, std::string& error) {
    Cartridge next;
    if (!InspectGbCartridgeHeader(rom, next.header_, error)) { return false; }
    switch (next.header_.cartridge_type) {
    case 0: case 8: case 9: next.mapper_ = Mapper::Rom; break;
    case 1: case 2: case 3: next.mapper_ = Mapper::Mbc1; break;
    case 5: case 6: next.mapper_ = Mapper::Mbc2; next.header_.ram_size = 512; break;
    case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: next.mapper_ = Mapper::Mbc3; break;
    case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: next.mapper_ = Mapper::Mbc5; break;
    default: error = "GB cartridge mapper is not supported yet"; return false;
    }
    if (next.header_.rom_size == 0 || rom.size() != next.header_.rom_size || next.header_.ram_size_code > 5) {
        error = "GB cartridge size does not match its header"; return false;
    }
    next.rom_ = rom;
    const auto type = next.header_.cartridge_type;
    if (type != 0 && type != 1) { next.ram_.assign(next.header_.ram_size, 0xFF); }
    if (next.header_.rtc) { next.clock_.Reset(); }
    next.Reset();
    *this = std::move(next);
    return true;
}

bool Cartridge::Load(const std::filesystem::path& path, std::string& error) {
    std::vector<uint8_t> rom;
    if (!core::ReadWholeFile(path, rom, error, 1, 0x800000)) { return false; }
    Cartridge next;
    if (!next.Load(rom, error)) { return false; }
    auto save = path; save.replace_extension(".sav");
    if (!next.LoadBattery(save, error)) { return false; }
    *this = std::move(next);
    return true;
}

namespace {
constexpr int64_t kRtcPeriod = 512LL * 86400;
constexpr size_t kRtcFooter32 = 44; // VBA/mGBA/SameBoy embedded MBC3 RTC trailer (32-bit timestamp)
constexpr size_t kRtcFooter64 = 48; // Same trailer with a 64-bit Unix timestamp

// MBC3 counts elapsed days rather than calendar dates. A fixed origin lets the shared clock keep that count.
int64_t RtcEpoch() noexcept {
    std::tm epoch{}; epoch.tm_year = 100; epoch.tm_mon = 0; epoch.tm_mday = 1;
    return core::CivilSeconds(epoch);
}

int64_t CurrentUnixSeconds() noexcept {
    return core::fixed_console_time != 0 ? static_cast<int64_t>(core::fixed_console_time)
        : static_cast<int64_t>(std::time(nullptr));
}

uint32_t ReadLe32(const uint8_t* data) noexcept {
    return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
        (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

void AppendLe32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 24));
}
} // namespace

bool Cartridge::ValidSaveSize(bool rtc, size_t ram_size, size_t file_size) noexcept {
    if (ram_size == 0) { return false; }
    if (file_size == ram_size) { return true; }
    return rtc && (file_size == ram_size + kRtcFooter32 || file_size == ram_size + kRtcFooter64);
}

bool Cartridge::LoadBattery(const std::filesystem::path& path, std::string& error) {
    if (!header_.battery || path.empty()) { return true; }
    rtc_footer_bytes_ = 0;
    std::vector<uint8_t> footer;
    if (!ram_.empty()) {
        std::error_code ec;
        const bool exists = std::filesystem::exists(path, ec);
        if (ec) { error = "Cannot check GB save file: " + ec.message(); return false; }
        if (exists) {
            std::vector<uint8_t> bytes;
            const size_t limit = ram_.size() + (header_.rtc ? kRtcFooter64 : 0);
            if (!core::ReadWholeFile(path, bytes, error, 1, limit)) { return false; }
            if (!ValidSaveSize(header_.rtc, ram_.size(), bytes.size())) {
                error = "GB save size does not match cartridge RAM"; return false;
            }
            if (bytes.size() > ram_.size()) {
                footer.assign(bytes.begin() + static_cast<std::ptrdiff_t>(ram_.size()), bytes.end());
                rtc_footer_bytes_ = static_cast<uint8_t>(footer.size());
                bytes.resize(ram_.size());
            }
            ram_ = std::move(bytes);
        }
        file_ = core::BatteryFile(path);
    }
    if (header_.rtc) {
        // Keep the shared clock file if one is already next to the ROM; otherwise honor an embedded
        // mGBA/VBA/SameBoy RTC footer inside the .sav so saves from other emulators work as-is.
        auto sidecar = path; sidecar.replace_extension(".rtc");
        std::ifstream rtc(sidecar);
        std::string line;
        if (std::getline(rtc, line)) {
            rtc_path_ = std::move(sidecar);
            rtc_control_ = clock_.Load(rtc_path_);
            if (!(rtc >> halted_seconds_) || halted_seconds_ < 0 || halted_seconds_ >= kRtcPeriod) { halted_seconds_ = 0; }
            rtc_control_ &= 0xC0;
        } else if (!footer.empty()) {
            rtc_path_.clear();
            clock_.DetachFile();
            LoadRtcFooter(footer.data(), footer.size());
        } else {
            rtc_path_ = std::move(sidecar);
            rtc_control_ = clock_.Load(rtc_path_);
            clock_.Reset();
        }
    }
    return true;
}

void Cartridge::Reset() noexcept {
    rom_bank_ = 1; upper_bank_ = 0; mode_ = 0; ram_enabled_ = false;
    latch_write_ = 0xFF; rtc_latched_valid_ = false; rumble_active_ = false;
}

size_t Cartridge::RamOffset(uint16_t address) const noexcept {
    size_t bank = 0;
    switch (mapper_) {
    case Mapper::Rom: break;
    case Mapper::Mbc2: return address & 0x1FF;
    case Mapper::Mbc3: case Mapper::Mbc5: bank = upper_bank_; break;
    case Mapper::Mbc1: if (mode_ != 0) { bank = upper_bank_; } break;
    }
    return (bank * 0x2000 + (address & 0x1FFF)) % ram_.size();
}

uint8_t Cartridge::Read8(uint16_t address) const noexcept {
    if (address < 0x8000) {
        if (rom_.empty()) { return 0xFF; }
        size_t bank = address >> 14;
        switch (mapper_) {
        case Mapper::Rom: break;
        case Mapper::Mbc2: case Mapper::Mbc3: case Mapper::Mbc5:
            bank = address < 0x4000 ? 0 : rom_bank_; break;
        case Mapper::Mbc1:
            bank = address < 0x4000 ? (mode_ != 0 ? upper_bank_ << 5 : 0) : (upper_bank_ << 5) | rom_bank_;
            break;
        }
        return rom_[(bank * 0x4000 + (address & 0x3FFF)) % rom_.size()];
    }
    if (address >= 0xA000 && address < 0xC000 && mapper_ == Mapper::Mbc3 && ram_enabled_ && upper_bank_ > 3) {
        if (!header_.rtc || upper_bank_ < 8 || upper_bank_ > 12) { return 0xFF; }
        return (rtc_latched_valid_ ? rtc_latched_ : RtcRegisters())[upper_bank_ - 8];
    }
    if (address >= 0xA000 && address < 0xC000 && !ram_.empty() && (mapper_ == Mapper::Rom || ram_enabled_)) {
        const auto value = ram_[RamOffset(address)];
        return mapper_ == Mapper::Mbc2 ? 0xF0 | (value & 15) : value;
    }
    return 0xFF;
}

void Cartridge::Write8(uint16_t address, uint8_t value) {
    if (address < 0x8000) {
        switch (mapper_) {
        case Mapper::Rom: break;
        case Mapper::Mbc2:
            if (address < 0x4000) {
                if ((address & 0x100) == 0) { ram_enabled_ = (value & 15) == 10; }
                else { rom_bank_ = value & 15; if (rom_bank_ == 0) { rom_bank_ = 1; } }
            }
            break;
        case Mapper::Mbc3:
            if (address < 0x2000) { ram_enabled_ = (value & 15) == 10; }
            else if (address < 0x4000) { rom_bank_ = value & 127; if (rom_bank_ == 0) { rom_bank_ = 1; } }
            else if (address < 0x6000) { upper_bank_ = value; }
            else {
                if (latch_write_ == 0 && value == 1 && header_.rtc) { rtc_latched_ = RtcRegisters(); rtc_latched_valid_ = true; }
                latch_write_ = value;
            }
            break;
        case Mapper::Mbc5:
            if (address < 0x2000) { ram_enabled_ = (value & 15) == 10; }
            else if (address < 0x3000) { rom_bank_ = (rom_bank_ & 0x100) | value; }
            else if (address < 0x4000) { rom_bank_ = (rom_bank_ & 255) | ((value & 1) << 8); }
            else if (address < 0x6000) {
                upper_bank_ = value & (header_.rumble ? 7 : 15);
                rumble_active_ = header_.rumble && (value & 8) != 0;
            }
            break;
        case Mapper::Mbc1:
            if (address < 0x2000) { ram_enabled_ = (value & 15) == 10; }
            else if (address < 0x4000) { rom_bank_ = value & 31; if (rom_bank_ == 0) { rom_bank_ = 1; } }
            else if (address < 0x6000) { upper_bank_ = value & 3; }
            else { mode_ = value & 1; }
            break;
        }
    } else if (address >= 0xA000 && address < 0xC000 && mapper_ == Mapper::Mbc3 && ram_enabled_ && upper_bank_ > 3) {
        if (header_.rtc && upper_bank_ >= 8 && upper_bank_ <= 12) { WriteRtc(value); }
    } else if (address >= 0xA000 && address < 0xC000 && !ram_.empty() && (mapper_ == Mapper::Rom || ram_enabled_)) {
        if (mapper_ == Mapper::Mbc2) { value &= 15; }
        auto& byte = ram_[RamOffset(address)];
        if (byte != value) { byte = value; file_.Changed(); }
    }
}

void Cartridge::LoadRtcFooter(const uint8_t* data, size_t size) noexcept {
    const int64_t sec = static_cast<int64_t>(ReadLe32(data) % 60);
    const int64_t min = static_cast<int64_t>(ReadLe32(data + 4) % 60);
    const int64_t hour = static_cast<int64_t>(ReadLe32(data + 8) % 24);
    const int64_t dl = static_cast<int64_t>(ReadLe32(data + 12) & 0xFF);
    const uint8_t dh = static_cast<uint8_t>(ReadLe32(data + 16) & 0xC1);
    rtc_latched_ = {
        static_cast<uint8_t>(ReadLe32(data + 20) & 0x3F),
        static_cast<uint8_t>(ReadLe32(data + 24) & 0x3F),
        static_cast<uint8_t>(ReadLe32(data + 28) & 0x1F),
        static_cast<uint8_t>(ReadLe32(data + 32) & 0xFF),
        static_cast<uint8_t>(ReadLe32(data + 36) & 0xC1),
    };
    rtc_latched_valid_ = true;
    rtc_control_ = dh & 0xC0;
    int64_t seconds = sec + min * 60 + hour * 3600 + (dl + ((dh & 1) << 8)) * 86400LL;
    int64_t saved_ts = static_cast<int64_t>(ReadLe32(data + 40));
    if (size == kRtcFooter64) {
        const uint64_t hi = ReadLe32(data + 44);
        saved_ts = static_cast<int64_t>((hi << 32) | static_cast<uint64_t>(ReadLe32(data + 40)));
    }
    if ((rtc_control_ & 0x40) == 0 && saved_ts > 0) {
        const int64_t now = CurrentUnixSeconds();
        if (now > saved_ts) {
            seconds += now - saved_ts;
            if (seconds >= kRtcPeriod) {
                rtc_control_ |= 0x80;
                seconds %= kRtcPeriod;
            }
        }
    }
    halted_seconds_ = seconds % kRtcPeriod;
    SetRtcSeconds(halted_seconds_);
}

std::vector<uint8_t> Cartridge::SaveBytes() const {
    if (!header_.rtc || rtc_footer_bytes_ == 0) { return ram_; }
    std::vector<uint8_t> out;
    out.reserve(ram_.size() + rtc_footer_bytes_);
    out.insert(out.end(), ram_.begin(), ram_.end());
    const auto current = RtcRegisters();
    const auto latched = rtc_latched_valid_ ? rtc_latched_ : current;
    for (uint8_t v : current) { AppendLe32(out, v); }
    for (uint8_t v : latched) { AppendLe32(out, v); }
    const uint64_t now = static_cast<uint64_t>(std::max<int64_t>(0, CurrentUnixSeconds()));
    AppendLe32(out, static_cast<uint32_t>(now & 0xFFFFFFFFu));
    if (rtc_footer_bytes_ == kRtcFooter64) {
        AppendLe32(out, static_cast<uint32_t>(now >> 32));
    }
    return out;
}

std::array<uint8_t, 5> Cartridge::RtcRegisters() const noexcept {
    int64_t seconds = (rtc_control_ & 0x40) != 0 ? halted_seconds_ : clock_.Seconds() - RtcEpoch();
    if (seconds >= kRtcPeriod) { rtc_control_ |= 0x80; }
    seconds = (seconds % kRtcPeriod + kRtcPeriod) % kRtcPeriod;
    return {static_cast<uint8_t>(seconds % 60), static_cast<uint8_t>((seconds / 60) % 60),
        static_cast<uint8_t>((seconds / 3600) % 24), static_cast<uint8_t>(seconds / 86400),
        static_cast<uint8_t>(rtc_control_ | ((seconds / 86400 >> 8) & 1))};
}

void Cartridge::SetRtcSeconds(int64_t seconds) noexcept {
    const auto registers = clock_.ReadAt(RtcEpoch() + seconds, true, 0);
    clock_.Write(registers, true, true, 0);
}

void Cartridge::WriteRtc(uint8_t value) {
    auto registers = RtcRegisters();
    const auto index = upper_bank_ - 8;
    registers[index] = value;
    registers[0] %= 60; registers[1] %= 60; registers[2] %= 24;
    const int64_t seconds = registers[0] + registers[1] * 60 + registers[2] * 3600 +
        (registers[3] + ((registers[4] & 1) << 8)) * 86400LL;
    rtc_control_ = registers[4] & 0xC0;
    halted_seconds_ = seconds;
    SetRtcSeconds(seconds);
    if (rtc_footer_bytes_ != 0) { file_.Changed(); }
}

bool Cartridge::Flush(std::string& error) {
    if (!header_.battery) { return true; }
    if (header_.rtc) {
        const auto previous_control = rtc_control_;
        RtcRegisters();
        if (rtc_control_ != previous_control) {
            clock_.MarkChanged();
            if (rtc_footer_bytes_ != 0) { file_.Changed(); }
        }
    }
    if (!file_.Flush(SaveBytes(), error)) { return false; }
    if (!header_.rtc || rtc_path_.empty() || !clock_.changed()) { return true; }
    if (!clock_.Flush(error, rtc_control_)) { return false; }
    std::vector<uint8_t> bytes;
    if (!core::ReadWholeFile(rtc_path_, bytes, error)) { clock_.MarkChanged(); return false; }
    const auto frozen = std::to_string(halted_seconds_) + "\n";
    bytes.insert(bytes.end(), frozen.begin(), frozen.end());
    if (!core::WriteFileReplacing(rtc_path_, bytes, error)) { clock_.MarkChanged(); return false; }
    return true;
}

void Cartridge::SyncState(core::StateStream& s) {
    s.Tag("GBCT");
    uint64_t identity = core::StateStream::BiosId(rom_), expected = identity;
    s.Value(identity); s.Require(identity == expected);
    s.Value(rom_bank_); s.Value(upper_bank_); s.Value(mode_); s.Value(ram_enabled_);
    const auto before = s.loading() ? ram_ : std::vector<uint8_t>{};
    s.Buffer(ram_);
    s.Value(latch_write_); s.Value(rtc_control_); s.Value(rtc_latched_);
    s.Value(halted_seconds_); s.Value(rtc_latched_valid_); s.Value(rumble_active_); clock_.SyncState(s);
    s.Require(rom_bank_ <= (mapper_ == Mapper::Mbc5 ? 511 : mapper_ == Mapper::Mbc3 ? 127 : mapper_ == Mapper::Mbc2 ? 15 : 31));
    s.Require((mapper_ == Mapper::Mbc5 || rom_bank_ != 0) && mode_ < 2);
    s.Require(mapper_ != Mapper::Mbc1 || upper_bank_ < 4);
    s.Require(mapper_ != Mapper::Mbc5 || upper_bank_ < (header_.rumble ? 8 : 16));
    s.Require(!rumble_active_ || (mapper_ == Mapper::Mbc5 && header_.rumble));
    s.Require(halted_seconds_ >= 0 && halted_seconds_ < kRtcPeriod && (rtc_control_ & 0x3F) == 0);
    if (s.loading() && s.ok() && before != ram_) { file_.Rewound(); }
}

} // namespace emugbds::ingb
