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
    void Reset();
    bool RunFrame(std::string& error);
    const std::vector<int16_t>& samples() const noexcept { return bus_.apu().samples(); }
    void ClearSamples() noexcept { bus_.apu().ClearSamples(); }
    const Ppu::Frame& frame() const noexcept { return bus_.ppu().frame(); }
    void SetButtons(uint8_t pressed) noexcept { bus_.SetButtons(pressed); }
    bool FlushSave(std::string& error) { return bus_.cartridge().Flush(error); }
    void DetachSaveFile() noexcept { bus_.cartridge().DetachFile(); }
    std::vector<uint8_t> SaveState();
    bool SaveState(std::vector<uint8_t>& bytes, std::string& error);
    bool LoadState(const std::vector<uint8_t>& bytes, std::string& error);
    MemoryBus& bus() noexcept { return bus_; }
    const MemoryBus& bus() const noexcept { return bus_; }
    const Sm83Cpu& cpu() const noexcept { return cpu_; }
    Sm83Cpu& cpu() noexcept { return cpu_; }

private:
    void SyncState(core::StateStream& s);
    MemoryBus bus_;
    Sm83Cpu cpu_;
    GbModel requested_model_ = GbModel::Auto, model_ = GbModel::Dmg;
    uint64_t frame_target_ = 0;
    bool loaded_ = false;
};

} // namespace emugbds::ingb
