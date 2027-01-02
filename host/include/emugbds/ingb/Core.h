#pragma once

#include "emugbds/ingb/MemoryBus.h"
#include "emugbds/ingb/Sm83Cpu.h"

namespace emugbds::ingb {

enum class GbModel : uint8_t { Auto, Dmg, Mgb, Cgb };

class Core {
public:
    bool LoadRom(const std::filesystem::path& path, std::string& error);
    bool LoadRom(const std::vector<uint8_t>& bytes, std::string& error);
    bool LoadBootRom(const std::filesystem::path& path, std::string& error);
    bool LoadBootRom(const std::vector<uint8_t>& bytes, std::string& error) { return bus_.LoadBootRom(bytes, error); }
    void SetModel(GbModel model) noexcept { requested_model_ = model; }
    GbModel model() const noexcept { return model_; }
    // A DMG game made for the Super Game Boy starts on one; takes effect on Reset.
    void SetSgb(bool enabled) noexcept { sgb_enabled_ = enabled; }
    void SetLink(SerialLink* link) { bus_.serial().set_link(link); }
    void SetRomPatches(std::vector<RomPatch> patches) { bus_.SetRomPatches(std::move(patches)); }
    void ClearRomPatches() noexcept { bus_.ClearRomPatches(); }
    void Reset();
    bool RunFrame(std::string& error);
    const std::vector<int16_t>& samples() const noexcept { return bus_.apu().samples(); }
    void ClearSamples() noexcept { bus_.apu().ClearSamples(); }
    const Ppu::Frame& frame() const noexcept { return bus_.ppu().frame(); }
    // What the TV shows: frame(), or on a Super Game Boy its colors and, once the game has sent one, its border.
    struct Picture { unsigned width, height; const uint32_t* pixels; };
    Picture picture() const noexcept;
    void SetButtons(uint8_t pressed) noexcept { bus_.SetButtons(pressed); }
    bool FlushSave(std::string& error) { return bus_.cartridge().Flush(error); }
    bool rumble_active() const noexcept { return bus_.rumble_active(); }
    void DetachSaveFile() noexcept { bus_.cartridge().DetachFile(); }
    std::vector<uint8_t> SaveState();
    bool SaveState(std::vector<uint8_t>& bytes, std::string& error);
    bool LoadState(const std::vector<uint8_t>& bytes, std::string& error);
    MemoryBus& bus() noexcept { return bus_; }
    const MemoryBus& bus() const noexcept { return bus_; }
    const Sm83Cpu& cpu() const noexcept { return cpu_; }
    Sm83Cpu& cpu() noexcept { return cpu_; }

private:
    void FlushSaveWhenIdle();
    void SyncState(core::StateStream& s);
    MemoryBus bus_;
    Sm83Cpu cpu_;
    GbModel requested_model_ = GbModel::Auto, model_ = GbModel::Dmg;
    uint64_t frame_target_ = 0;
    uint64_t save_revision_ = 0;
    uint32_t save_idle_frames_ = 0;
    bool loaded_ = false, sgb_enabled_ = false;
};

} // namespace emugbds::ingb
