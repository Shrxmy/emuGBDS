#include "emugbds/cores/InHouseGbCoreAdapter.h"
#include "emugbds/boot/BootPolicy.h"
#include "emugbds/inds/UdpWifiLink.h"
#include "emugbds/input/GbaKeys.h"
#include <algorithm>
#include <cctype>
#include <iostream>

namespace emugbds::cores {
namespace {

// The link cable between two windows: the DS's local wireless, on ports of its own. A packet is kind, sender, receiver,
// sequence and value.
class CableLink final : public ingb::SerialLink {
public:
    static constexpr uint16_t kFirstPort = inds::UdpWifiLink::kFirstPort + inds::UdpWifiLink::kPorts;
    CableLink(const std::string& peer_ips, int player)
        : link_(kFirstPort, inds::UdpWifiLink::kPorts, inds::UdpWifiLink::kWaitMs, peer_ips, player) { if (!link_.open()) std::cerr << "[ingb] link cable off: " << link_.error() << "\n"; }

    bool Exchange(const std::vector<ingb::SerialPacket>& sent, std::vector<ingb::SerialPacket>& received) override {
        received.clear();
        std::vector<inds::WifiPacket> out, in;
        for (const auto& packet : sent) {
            out.push_back({});
            out.back().frame = {static_cast<uint8_t>(packet.reply ? 1 : 0), link_.slot(), other_, packet.sequence, packet.value};
        }
        std::vector<inds::MacAddress> peers;
        link_.Exchange({'G', 'B', 0, 0, 0, link_.slot()}, out, in, peers);
        for (const auto& packet : in) {
            const auto& frame = packet.frame; // from another process
            if (frame.size() == 5 && frame[0] < 2 && frame[1] == other_ && frame[2] == link_.slot()) {
                received.push_back({frame[0] == 1, frame[3], frame[4]});
            }
        }
        // A cable has two ends: of the windows using theirs, the first is joined to the second, the third to the fourth.
        std::vector<uint8_t> slots{link_.slot()};
        for (const auto& mac : peers) slots.push_back(mac[5]);
        std::sort(slots.begin(), slots.end());
        const size_t end = static_cast<size_t>(std::find(slots.begin(), slots.end(), link_.slot()) - slots.begin()) ^ 1u;
        other_ = end < slots.size() ? slots[end] : kNobody;
        return other_ != kNobody;
    }
    void Leave() override { link_.Leave(); other_ = kNobody; }

private:
    static constexpr uint8_t kNobody = 0xFF;
    inds::UdpWifiLink link_;
    uint8_t other_ = kNobody;
};

} // namespace

bool InHouseGbCoreAdapter::Configure(const core::BootRequest& request, std::string&) {
    gb_boot_rom_path_ = request.gb_boot_rom_path;
    gbc_boot_rom_path_ = request.gbc_boot_rom_path;
    set_save_in_memory(request.save_in_memory);
    link_cable_ = request.local_wireless;
    lan_peer_ip_ = request.lan_peer_ip;
    lan_player_slot_ = request.lan_player_slot;
    super_game_boy_ = request.super_game_boy;
    return true;
}

bool InHouseGbCoreAdapter::Initialize(std::string&) {
    if (!core_) core_ = std::make_unique<ingb::Core>();
    return true;
}

bool InHouseGbCoreAdapter::SetBootRomPath(const std::filesystem::path& path, std::string& error) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        error = "Cannot open GB boot ROM: " + path.u8string();
        return false;
    }
    boot_rom_path_ = path;
    return true;
}

bool InHouseGbCoreAdapter::LoadPrimaryRom(const std::filesystem::path& path, std::string& error) {
    if (!Initialize(error) || !core_->LoadRom(path, error)) return false;
    // Extension and header both participate in Auto model selection.
    std::string extension = path.extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const bool cgb = extension == ".gbc" || (header().cgb_flag & 0x80) != 0;
    core_->SetModel(cgb ? ingb::GbModel::Cgb : ingb::GbModel::Dmg);
    core_->SetSgb(super_game_boy_);
    if (link_cable_ && !cable_) cable_ = std::make_unique<CableLink>(lan_peer_ip_, lan_player_slot_);
    core_->SetLink(link_cable_ ? cable_.get() : nullptr);
    if (save_in_memory_) core_->DetachSaveFile();
    const auto& boot = boot_rom_path_ ? boot_rom_path_ : cgb ? gbc_boot_rom_path_ : gb_boot_rom_path_;
    if (boot) {
        const auto check = boot::CheckSystemFile(*boot, cgb ? boot::SystemFile::GbcBoot : boot::SystemFile::GbBoot);
        if (!check.error.empty()) { error = check.error; return false; }
        if (!core_->LoadBootRom(*boot, error)) return false;
    }
    core_->Reset();
    buttons_ = 0;
    loaded_ = true;
    return true;
}

bool InHouseGbCoreAdapter::RunFrame(std::string& error) {
    if (!loaded_) { error = "No GB game is running"; return false; }
    return core_->RunFrame(error);
}

bool InHouseGbCoreAdapter::Reset(std::string& error) {
    if (!loaded_) { error = "No GB game is running"; return false; }
    core_->Reset(); buttons_ = 0; return true;
}

bool InHouseGbCoreAdapter::SaveState(std::vector<uint8_t>& out, std::string& error) {
    if (!loaded_) { error = "No GB game is running"; return false; }
    return core_->SaveState(out, error);
}

bool InHouseGbCoreAdapter::LoadState(const std::vector<uint8_t>& data, std::string& error) {
    if (!loaded_) { error = "No GB game is running"; return false; }
    if (!core_->LoadState(data, error)) return false;
    buttons_ = core_->bus().buttons();
    return true;
}

std::vector<core::UnsavedFile> InHouseGbCoreAdapter::UnsavedSaves() const {
    if (core_) {
        const auto& cart = core_->bus().cartridge();
        if (cart.file().dirty() && !cart.file().path().empty()) return {{cart.file().path(), cart.SaveBytes()}};
    }
    return {};
}

void InHouseGbCoreAdapter::Shutdown() noexcept {
    std::string error;
    if (core_ && !core_->FlushSave(error)) std::cerr << "[ingb] " << error << "\n";
    if (core_) core_->SetLink(nullptr);
    core_.reset(); cable_.reset(); loaded_ = false; buttons_ = 0;
}

void InHouseGbCoreAdapter::ApplyInputMasks(uint32_t press_mask, uint32_t release_mask) noexcept {
    constexpr input::GbaKey keys[] = {input::GbaKey::Right, input::GbaKey::Left, input::GbaKey::Up, input::GbaKey::Down,
        input::GbaKey::A, input::GbaKey::B, input::GbaKey::Select, input::GbaKey::Start};
    for (unsigned i = 0; i < 8; ++i) {
        const uint32_t mask = 1u << static_cast<unsigned>(keys[i]);
        if (press_mask & mask) buttons_ |= static_cast<uint8_t>(1u << i);
        if (release_mask & mask) buttons_ &= static_cast<uint8_t>(~(1u << i));
    }
    if (core_) core_->SetButtons(buttons_);
}

bool InHouseGbCoreAdapter::GetVideoFrame(runtime::VideoFrame& out) const noexcept {
    if (!loaded_) return false;
    const auto picture = core_->picture();
    out = {runtime::PixelFormat::ABGR8888, picture.width, picture.height, picture.pixels};
    return true;
}

bool InHouseGbCoreAdapter::GetAudioChunk(runtime::AudioChunk& out) const noexcept {
    if (!loaded_ || core_->samples().empty()) return false;
    out = {32768, 2, core_->samples().data(), core_->samples().size()};
    return true;
}

} // namespace emugbds::cores
