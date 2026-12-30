#pragma once

#include "emugbds/inds/DsiNand.h"
#include <string>
#include <vector>

namespace emugbds::inds {

// Read-only FAT16 view of partition zero (TWLN). No files are extracted to disk.
class DsiNandFs {
public:
    struct Entry {
        std::string name;
        uint16_t cluster = 0;
        uint32_t size = 0;
        bool directory = false;
    };
    explicit DsiNandFs(DsiNand& nand) : nand_(nand) {}
    bool Mount(std::string& error);
    bool ListDirectory(const std::string& path, std::vector<Entry>& entries, std::string& error);
    bool ReadFile(const std::string& path, std::vector<uint8_t>& bytes, std::string& error, size_t limit = SIZE_MAX);
    bool FindLauncherContent(std::string& app_path, std::string& error);
    bool FindTitleContent(uint64_t title_id, std::string& app_path, std::string& error);
    // Missing optional HWINFO / TWLCFG files yield empty vectors; malformed files report an error.
    bool ReadHardwareInfo(std::vector<uint8_t>& normal, std::vector<uint8_t>& serial, std::string& error);
    bool ReadSystemSettings(std::vector<uint8_t>& twlcfg, std::string& error);
    uint64_t sectors_read() const noexcept { return sectors_read_; }

private:
    bool FindContent(const std::string& content, std::string& app_path, std::string& error);
    bool Sector(uint32_t relative, DsiNand::Sector& bytes, std::string& error);
    bool Chain(uint16_t start, std::vector<uint16_t>& chain, std::string& error) const;
    bool Directory(uint16_t cluster, std::vector<Entry>& entries, std::string& error);
    bool Resolve(const std::string& path, Entry& entry, std::string& error);
    DsiNand& nand_;
    bool mounted_ = false;
    uint32_t start_ = 0, total_ = 0, root_ = 0, root_entries_ = 0, data_ = 0, clusters_ = 0;
    uint8_t sectors_per_cluster_ = 0;
    std::vector<uint8_t> fat_;
    uint64_t sectors_read_ = 0;
};

} // namespace emugbds::inds
