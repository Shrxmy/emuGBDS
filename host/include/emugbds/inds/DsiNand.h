#pragma once

#include "emugbds/inds/DsiCrypto.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace emugbds::core { class StateStream; }

namespace emugbds::inds {

// The backing image has no writable handle. Every guest write lives in overlay_.
class DsiNand {
public:
    static constexpr uint32_t kSectorSize = 512;
    using Sector = std::array<uint8_t, kSectorSize>;
    struct Identity {
        DsiCrypto::Block cid{};
        DsiCrypto::ConsoleId console{};
    };

    bool Open(const std::filesystem::path& path, std::string& error,
              const std::optional<Identity>& identity = std::nullopt);
    void Close();
    void SyncState(core::StateStream& s);
    bool ReadSectors(uint32_t sector, uint32_t count, uint8_t* out);
    bool WriteSectors(uint32_t sector, uint32_t count, const uint8_t* in);
    bool ReadDecryptedSector(uint32_t sector, Sector& out);
    bool VerifyDecryptedMbr();
    uint32_t sector_count() const noexcept { return sector_count_; }
    bool has_identity() const noexcept { return identity_.has_value(); }
    bool has_footer() const noexcept { return has_footer_; }
    const std::optional<Identity>& identity() const noexcept { return identity_; }

private:
    bool InRange(uint32_t sector, uint32_t count) const noexcept;
    std::ifstream base_;
    uint32_t sector_count_ = 0;
    bool has_footer_ = false;
    std::optional<Identity> identity_;
    DsiCrypto::NandKeys keys_{};
    std::unordered_map<uint32_t, Sector> overlay_;
    static constexpr uint32_t kReadAheadSectors = 128; // 64 KiB read-ahead cache for read-only base_
    std::vector<uint8_t> read_buf_;
    uint32_t read_buf_start_ = 0;
    uint32_t read_buf_count_ = 0;
};

} // namespace emugbds::inds
