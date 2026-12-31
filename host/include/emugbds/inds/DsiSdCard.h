#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
namespace emugbds::core { class StateStream; }
namespace emugbds::inds {
// External SDHC storage. The base image is opened read-only; writes are volatile.
class DsiSdCard {
public:
    using Sector = std::array<uint8_t, 512>;
    DsiSdCard() { Create(); }
    void Create();
    void Close();
    bool Open(const std::filesystem::path& path, std::string& error);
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
};
}
