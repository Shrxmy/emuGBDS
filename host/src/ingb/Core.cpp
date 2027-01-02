#include "emugbds/ingb/Core.h"
#include "emugbds/core/StateStream.h"
#include <iostream>

namespace emugbds::ingb {

bool Core::LoadRom(const std::filesystem::path& path, std::string& error) {
    if (!bus_.cartridge().Load(path, error)) { return false; }
    ClearRomPatches();
    loaded_ = true; Reset(); return true;
}

bool Core::LoadRom(const std::vector<uint8_t>& bytes, std::string& error) {
    if (!bus_.cartridge().Load(bytes, error)) { return false; }
    ClearRomPatches();
    loaded_ = true; Reset(); return true;
}

bool Core::LoadBootRom(const std::filesystem::path& path, std::string& error) {
    std::vector<uint8_t> bytes;
    return core::ReadWholeFile(path, bytes, error, 1, 2304) && bus_.LoadBootRom(bytes, error);
}

void Core::Reset() {
    bus_.Reset(); cpu_.Reset(); frame_target_ = 0;
    save_revision_ = bus_.cartridge().file().revision();
    save_idle_frames_ = 0;
    model_ = requested_model_ == GbModel::Auto ?
        ((bus_.cartridge().header().cgb_flag & 0x80) != 0 ? GbModel::Cgb : GbModel::Dmg) : requested_model_;
    bus_.SetSgb(sgb_enabled_ && model_ != GbModel::Cgb && bus_.cartridge().header().sgb);
    if (bus_.sgb()) { bus_.sgb()->Compose(sgb_enabled_); }
    // While the CGB boot ROM is mapped it draws its full-color logo, then writes KEY0 before jumping to 0100h.
    const bool dmg_compat = !bus_.boot_mapped() && (bus_.cartridge().header().cgb_flag & 0x80) == 0;
    bus_.SetCgb(model_ == GbModel::Cgb, dmg_compat);
    if (bus_.boot_mapped()) { return; }
    cpu_.pc = 0x100; cpu_.sp = 0xFFFE;
    cpu_.a = model_ == GbModel::Mgb ? 0xFF : model_ == GbModel::Cgb ? 0x11 : 1;
    cpu_.f = 0xB0; cpu_.b = 0; cpu_.c = 0x13; cpu_.d = 0; cpu_.e = 0xD8; cpu_.h = 1; cpu_.l = 0x4D;
    if (bus_.sgb()) { cpu_.f = 0; cpu_.c = 0x14; cpu_.e = 0; cpu_.h = 0xC0; cpu_.l = 0x60; }
    if (model_ == GbModel::Cgb) {
        cpu_.f = 0x80; cpu_.c = 0; cpu_.d = 0xFF; cpu_.e = 0x56; cpu_.h = 0; cpu_.l = 0x0D;
        constexpr uint16_t colors[] = {0x7FFF, 0x56B5, 0x294A, 0};
        for (uint16_t index : {uint16_t{0xFF68}, uint16_t{0xFF6A}}) {
            bus_.Write8(index, 0x80);
            for (unsigned i = 0; i < 32; ++i) {
                bus_.Write8(index + 1, static_cast<uint8_t>(colors[i & 3]));
                bus_.Write8(index + 1, static_cast<uint8_t>(colors[i & 3] >> 8));
            }
        }
    }
    // The divider has already run during the boot ROM, even when the host skips its animation.
    for (unsigned i = 0; i < 0xABCC / 4; ++i) { bus_.timers().TickM(); }
    bus_.Write8(0xFF00, 0x30); bus_.Write8(0xFF0F, 1);
    bus_.Write8(0xFF40, 0x91); bus_.Write8(0xFF47, 0xFC);
    bus_.Write8(0xFF48, 0xFF); bus_.Write8(0xFF49, 0xFF);
    bus_.Write8(0xFF26, 0x80);
    constexpr uint8_t sound[] = {0x80, 0xBF, 0xF3, 0xFF, 0xBF, 0xFF, 0x3F, 0, 0xFF, 0xBF,
        0x7F, 0xFF, 0x9F, 0xFF, 0xBF, 0xFF, 0xFF, 0, 0, 0xBF, 0x77, 0xF3, 0xF1};
    for (unsigned i = 0; i < sizeof(sound); ++i) { bus_.Write8(static_cast<uint16_t>(0xFF10 + i), sound[i]); }
}

bool Core::RunFrame(std::string& error) {
    if (!loaded_) { error = "No GB cartridge loaded"; return false; }
    ClearSamples();
    frame_target_ += 70224;
    while (bus_.dots() < frame_target_) {
        if (cpu_.Step(bus_) == 0) {
            // STOP freezes the hardware clock, but the host must still return its last frame.
            frame_target_ = bus_.dots();
            break;
        }
        if (cpu_.locked()) { error = "GB CPU entered an invalid opcode lock"; frame_target_ = bus_.dots(); return false; }
    }
    if (bus_.sgb()) { bus_.sgb()->Compose(sgb_enabled_); }
    FlushSaveWhenIdle();
    return true;
}

void Core::FlushSaveWhenIdle() {
    // Same ~1-second quiet flush as GBA so in-game saves & link trades hit disk before shutdown.
    constexpr uint32_t kIdleFrames = 60u;
    const auto& file = bus_.cartridge().file();
    if (file.revision() != save_revision_) {
        save_revision_ = file.revision();
        save_idle_frames_ = 0u;
    } else if (file.dirty() && ++save_idle_frames_ >= kIdleFrames) {
        std::string error;
        if (!FlushSave(error)) {
            std::cerr << "[ingb] " << error << "\n";
            save_idle_frames_ = 0u;
        }
    }
}

Core::Picture Core::picture() const noexcept {
    const auto* sgb = bus_.sgb();
    if (sgb == nullptr) { return {Ppu::kWidth, Ppu::kHeight, frame().data()}; }
    return {sgb->bordered() ? Sgb::kWidth : Ppu::kWidth, sgb->bordered() ? Sgb::kHeight : Ppu::kHeight, sgb->picture().data()};
}

void Core::SyncState(core::StateStream& s) {
    s.Tag("GBCO");
    s.Value(requested_model_); s.Value(model_); s.Value(frame_target_); s.Value(loaded_);
    s.Require(requested_model_ <= GbModel::Cgb && model_ >= GbModel::Dmg && model_ <= GbModel::Cgb && loaded_);
    cpu_.SyncState(s); bus_.SyncState(s);
    // An instruction can finish a full 128-block GDMA after crossing the frame boundary.
    s.Require(frame_target_ <= bus_.dots() && bus_.dots() - frame_target_ < 4096 + 24);
}

std::vector<uint8_t> Core::SaveState() {
    std::vector<uint8_t> bytes;
    core::StateStream::Save([&](core::StateStream& s) { SyncState(s); }, bytes);
    return bytes;
}

bool Core::SaveState(std::vector<uint8_t>& bytes, std::string& error) {
    if (!loaded_) { error = "No GB cartridge loaded"; return false; }
    bytes = SaveState(); return true;
}

bool Core::LoadState(const std::vector<uint8_t>& bytes, std::string& error) {
    if (!loaded_) { error = "No GB cartridge loaded"; return false; }
    const bool loaded = core::StateStream::Load([&](core::StateStream& s) { SyncState(s); }, bytes, error);
    if (bus_.sgb()) { bus_.sgb()->Compose(sgb_enabled_); }
    return loaded;
}

} // namespace emugbds::ingb
