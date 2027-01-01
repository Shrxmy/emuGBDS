#include "emugbds/cores/InHouseGbaCoreAdapter.h"

#include "emugbds/inds/UdpWifiLink.h"

#include <algorithm>
#include <iostream>

namespace emugbds::cores {
namespace {

// All GBA serial accessories share the existing UDP transport and ports. Multi-Player retains its ten-byte wire packet;
// other modes append a kind, the upper data halfword and up to 255 RFU words. Integer fields are little-endian.
class CableLink final : public ingba::MultiplayerLink {
public:
    static constexpr uint16_t kFirstPort = inds::UdpWifiLink::kFirstPort + 2u * inds::UdpWifiLink::kPorts; // after the GB's
    CableLink(const std::string& peer_ips, int player) : link_(kFirstPort, kWindows, inds::UdpWifiLink::kWaitMs, peer_ips, player) {
        if (!link_.open()) {
            std::cerr << "[ingba] link cable off: " << link_.error() << "\n";
        }
    }

    ingba::MultiplayerSeat Exchange(const std::vector<ingba::MultiplayerPacket>& sent,
                                    std::vector<ingba::MultiplayerPacket>& received) override {
        received.clear();
        std::vector<inds::WifiPacket> out;
        for (const auto& p : sent) {
            const auto byte = [](uint32_t value, uint32_t index) { return static_cast<uint8_t>(value >> (index * 8u)); };
            out.push_back({});
            auto& f = out.back().frame;
            f = {static_cast<uint8_t>(p.start ? 1u : 0u), link_.slot(), byte(p.sequence, 0u), byte(p.sequence, 1u),
                byte(p.value, 0u), byte(p.value, 1u), byte(p.cycles, 0u), byte(p.cycles, 1u), byte(p.cycles, 2u), byte(p.cycles, 3u)};
            if (p.kind != ingba::SerialPacketKind::Multiplayer) {
                f.insert(f.end(), {static_cast<uint8_t>(p.kind), byte(p.value, 2u), byte(p.value, 3u)});
                for (const auto word : p.payload) {
                    for (uint32_t j = 0; j < 4; ++j) f.push_back(byte(word, j));
                }
            }
        }
        std::vector<inds::WifiPacket> in;
        std::vector<inds::MacAddress> peers;
        link_.Exchange({'G', 'B', 'A', mode_, 0u, link_.slot()}, out, in, peers);
        // The first window with its cable in use is the parent, and the others follow in their order.
        std::vector<uint8_t> slots{link_.slot()};
        for (const auto& mac : peers) {
            if (mac[0] == 'G' && mac[1] == 'B' && mac[2] == 'A' && mac[3] == mode_ && mac[5] < kWindows &&
                std::find(slots.begin(), slots.end(), mac[5]) == slots.end()) {
                slots.push_back(mac[5]);
            }
        }
        std::sort(slots.begin(), slots.end());
        const auto player = [&slots](uint8_t slot) {
            return static_cast<uint8_t>(std::find(slots.begin(), slots.end(), slot) - slots.begin());
        };
        for (const auto& packet : in) {
            const auto& f = packet.frame; // from another process
            // (Two PCs can both be player 1 by mistake: then neither hears the other.)
            if ((f.size() == 10u || (f.size() >= 13u && f.size() <= 1033u && (f.size() - 13u) % 4u == 0u &&
                    f[10] > 0u && f[10] <= static_cast<uint8_t>(ingba::SerialPacketKind::RfuDisconnect))) &&
                f[0] < 2u && f[1] != link_.slot() && player(f[1]) < slots.size()) {
                received.push_back({f[0] == 1u, player(f[1]), static_cast<uint16_t>(f[2] | (f[3] << 8u)),
                    static_cast<uint16_t>(f[4] | (f[5] << 8u)),
                    f[6] | (uint32_t{f[7]} << 8u) | (uint32_t{f[8]} << 16u) | (uint32_t{f[9]} << 24u)});
                if (f.size() >= 13u) {
                    auto& p = received.back();
                    p.kind = static_cast<ingba::SerialPacketKind>(f[10]);
                    p.value |= (uint32_t{f[11]} << 16u) | (uint32_t{f[12]} << 24u);
                    for (size_t j = 13u; j < f.size(); j += 4u) {
                        p.payload.push_back(f[j] | (uint32_t{f[j + 1]} << 8u) | (uint32_t{f[j + 2]} << 16u) | (uint32_t{f[j + 3]} << 24u));
                    }
                }
            }
        }
        return {player(link_.slot()), static_cast<uint8_t>(slots.size()), link_.slot()};
    }
    void Leave() override { link_.Leave(); }
    void SelectMode(uint8_t mode) override {
        // Keep the existing Multi-Player discovery identity (zero) for older windows using the same ten-byte protocol.
        mode_ = mode == 2u ? 0u : mode == 0u ? 1u : mode == 1u ? 2u : mode;
    }

private:
    static constexpr uint32_t kWindows = 4u;
    inds::UdpWifiLink link_;
    uint8_t mode_ = 0u;
};

} // namespace

core::EmuMode InHouseGbaCoreAdapter::mode() const noexcept {
    return core::EmuMode::GBA;
}

bool InHouseGbaCoreAdapter::Configure(const core::BootRequest& request, std::string&) {
    link_cable_ = request.local_wireless;
    wireless_adapter_ = request.gba_wireless_adapter;
    lan_peer_ip_ = request.lan_peer_ip;
    lan_player_slot_ = request.lan_player_slot;
    return true;
}

bool InHouseGbaCoreAdapter::Initialize(std::string& error) {
    if (initialized_) {
        return true;
    }

    // Each session starts from a fresh core (clean RAM); allocating here, not in Shutdown, keeps failures reportable.
    core_ = std::make_unique<ingba::Core>();
    if (!core_->Initialize(error)) {
        return false;
    }
    initialized_ = true;

    if (bios_path_.has_value() && !core_->LoadBios(*bios_path_, error)) {
        initialized_ = false;
        return false;
    }

    return true;
}

bool InHouseGbaCoreAdapter::LoadPrimaryRom(const std::filesystem::path& rom_path, std::string& error) {
    if (!initialized_ && !Initialize(error)) {
        return false;
    }
    if (!core_->LoadRom(rom_path, error)) {
        return false;
    }
    if (save_in_memory_) {
        core_->DetachSave();
    }
    if (link_cable_ && !cable_) {
        cable_ = std::make_unique<CableLink>(lan_peer_ip_, lan_player_slot_);
    }
    core_->SetLink(link_cable_ ? cable_.get() : nullptr);
    core_->SetWirelessAdapter(wireless_adapter_);
    loaded_ = true;
    return true;
}

bool InHouseGbaCoreAdapter::RunFrame(std::string& error) {
    if (!initialized_ || !loaded_) {
        error = "In-house GBA core is not ready to run";
        return false;
    }
    return core_->RunFrame(error);
}

bool InHouseGbaCoreAdapter::Reset(std::string& error) {
    if (!initialized_ || !loaded_) {
        error = "In-house GBA core is not ready to reset";
        return false;
    }
    return core_->Reset(error);
}

std::vector<core::UnsavedFile> InHouseGbaCoreAdapter::UnsavedSaves() const {
    if (core_) {
        const ingba::Backup& backup = core_->bus().backup();
        if (backup.file().dirty() && !backup.file().path().empty()) {
            return {{backup.file().path(), backup.data()}};
        }
    }
    return {};
}

bool InHouseGbaCoreAdapter::IsRunning() const noexcept {
    return initialized_ && loaded_ && core_->IsRunning();
}

void InHouseGbaCoreAdapter::Shutdown() noexcept {
    std::string error;
    if (initialized_ && !core_->FlushSave(error)) {
        std::cerr << "[ingba] " << error << "\n";
    }
    if (core_) {
        core_->SetLink(nullptr);
    }
    cable_.reset();
    core_.reset(); // frees the ROM image and the console's memory
    initialized_ = false;
    loaded_ = false;
}

bool InHouseGbaCoreAdapter::SetBiosPath(const std::filesystem::path& bios_path, std::string& error) {
    if (!std::filesystem::exists(bios_path)) {
        error = "GBA BIOS file does not exist: " + bios_path.u8string();
        return false;
    }
    bios_path_ = bios_path;
    if (initialized_) {
        return core_->LoadBios(*bios_path_, error);
    }
    return true;
}

void InHouseGbaCoreAdapter::ApplyInputMasks(uint32_t press_mask, uint32_t release_mask) noexcept {
    if (core_) {
        core_->ApplyInputMasks(press_mask, release_mask);
    }
}

bool InHouseGbaCoreAdapter::GetVideoFrame(runtime::VideoFrame& out_frame) const noexcept {
    if (!initialized_ || !loaded_ || !core_->IsRunning()) {
        return false;
    }
    out_frame.format = runtime::PixelFormat::ABGR8888;
    out_frame.width = core_->video_width();
    out_frame.height = core_->video_height();
    out_frame.pixels = core_->video_pixels();
    return out_frame.pixels != nullptr;
}

bool InHouseGbaCoreAdapter::GetAudioChunk(runtime::AudioChunk& out_chunk) const noexcept {
    if (!initialized_ || !loaded_ || !core_->IsRunning() || core_->audio_samples().empty()) {
        return false;
    }
    out_chunk.sample_rate = ingba::Apu::kSampleRate;
    out_chunk.channels = 2u;
    out_chunk.samples = core_->audio_samples().data();
    out_chunk.sample_count = core_->audio_samples().size();
    return true;
}


bool InHouseGbaCoreAdapter::SaveState(std::vector<uint8_t>& out, std::string& error) {
    if (!(initialized_ && loaded_)) {
        error = "No game is running";
        return false;
    }
    return core_->SaveState(out, error);
}

bool InHouseGbaCoreAdapter::LoadState(const std::vector<uint8_t>& data, std::string& error) {
    if (!(initialized_ && loaded_)) {
        error = "No game is running";
        return false;
    }
    return core_->LoadState(data, error);
}

} // namespace emugbds::cores
