#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <unordered_map>
namespace emugbds::core { class StateStream; }
namespace emugbds::inds {
// External SDHC storage. Writes stay in memory; only a card opened with write_back ever changes its image, in Flush.
class DsiSdCard {
public:
    using Sector = std::array<uint8_t, 512>;
    DsiSdCard() { Create(); }
    void Create();
    void Close();
    bool Open(const std::filesystem::path& path, std::string& error, bool write_back = false);
    // Writes the changed sectors into the image. True with nothing to do or without write_back; after an error they stay dirty.
    bool Flush(std::string& error);
    size_t dirty_sectors() const noexcept { return dirty_.size(); }
    bool ReadSectors(uint32_t sector, uint32_t count, uint8_t* out);
    bool WriteSectors(uint32_t sector, uint32_t count, const uint8_t* in);
    uint32_t sector_count() const noexcept { return sectors_; }
    void SyncState(core::StateStream& s);
private:
    bool InRange(uint32_t sector, uint32_t count) const;
    std::ifstream base_;
    uint32_t sectors_ = 0;
    uint64_t identity_ = 0;
    std::unordered_map<uint32_t, Sector> overlay_;
    std::filesystem::path path_; // empty: never written
    std::set<uint32_t> dirty_;   // may differ from the image
    // What flushed sectors held before. States are relative to the image as it was opened, so this keeps
    // the ones made this session loadable after a flush.
    std::unordered_map<uint32_t, Sector> original_;
};
}
