#include "emugbds/inds/DsiNand.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>
#include <vector>
#include <cstring>
#include <limits>

namespace emugbds::inds {

void DsiNand::Close() {
    base_.close();
    base_.clear();
    sector_count_ = 0;
    has_footer_ = false;
    identity_.reset();
    keys_ = {};
    overlay_.clear();
    read_buf_.clear();
    read_buf_start_ = 0;
    read_buf_count_ = 0;
}

bool DsiNand::Open(const std::filesystem::path& path, std::string& error, const std::optional<Identity>& identity) {
    Close();
    error.clear();
    base_.open(path, std::ios::binary | std::ios::in);
    if (!base_) {
        error = "Cannot open DSi NAND image for reading";
        return false;
    }
    base_.seekg(0, std::ios::end);
    const auto end = base_.tellg();
    uint64_t size = end < 0 ? 0 : static_cast<uint64_t>(end);
    std::array<uint8_t, 64> footer{};
    if (size >= footer.size()) {
        base_.seekg(static_cast<std::streamoff>(size - footer.size()));
        base_.read(reinterpret_cast<char*>(footer.data()), footer.size());
        constexpr char magic[] = "DSi eMMC CID/CPU";
        has_footer_ = base_.good() && std::memcmp(footer.data(), magic, 16) == 0;
        if (has_footer_) {
            size -= footer.size();
            Identity parsed;
            std::copy_n(footer.begin() + 16, 16, parsed.cid.begin());
            std::copy_n(footer.begin() + 32, 8, parsed.console.begin());
            identity_ = parsed;
        }
    }
    if (size == 0 || size % kSectorSize != 0 || size / kSectorSize > std::numeric_limits<uint32_t>::max()) {
        Close();
        error = "DSi NAND payload must contain whole 512-byte sectors";
        return false;
    }
    sector_count_ = static_cast<uint32_t>(size / kSectorSize);
    if (identity) {
        identity_ = identity;
    }
    if (identity_) {
        keys_ = DsiCrypto::DeriveNandKeys(identity_->console, identity_->cid);
    }
    base_.clear();
    return true;
}

bool DsiNand::InRange(uint32_t sector, uint32_t count) const noexcept {
    // Subtraction avoids an overflowing guest sector+count calculation.
    return base_.is_open() && sector <= sector_count_ && count <= sector_count_ - sector;
}

bool DsiNand::ReadSectors(uint32_t sector, uint32_t count, uint8_t* out) {
    if (!InRange(sector, count) || (count && !out)) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t current = sector + i;
        const auto found = overlay_.find(current);
        if (found != overlay_.end()) {
            std::copy(found->second.begin(), found->second.end(), out);
        } else {
            if (current < read_buf_start_ || current >= read_buf_start_ + read_buf_count_) {
                const uint32_t to_read = std::min(kReadAheadSectors, sector_count_ - current);
                read_buf_.resize(static_cast<size_t>(to_read) * kSectorSize);
                base_.clear();
                base_.seekg(static_cast<std::streamoff>(uint64_t{current} * kSectorSize));
                if (!base_.read(reinterpret_cast<char*>(read_buf_.data()), static_cast<std::streamsize>(read_buf_.size()))) {
                    read_buf_count_ = 0;
                    return false;
                }
                read_buf_start_ = current;
                read_buf_count_ = to_read;
            }
            const size_t offset = static_cast<size_t>(current - read_buf_start_) * kSectorSize;
            std::memcpy(out, read_buf_.data() + offset, kSectorSize);
        }
        out += kSectorSize;
    }
    return true;
}

bool DsiNand::WriteSectors(uint32_t sector, uint32_t count, const uint8_t* in) {
    if (!InRange(sector, count) || (count && !in)) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        std::copy_n(in, kSectorSize, overlay_[sector + i].begin());
        in += kSectorSize;
    }
    return true;
}

bool DsiNand::ReadDecryptedSector(uint32_t sector, Sector& out) {
    if (!identity_ || !ReadSectors(sector, 1, out.data())) {
        return false;
    }
    auto counter = DsiCrypto::Reverse(keys_.iv);
    DsiCrypto::AddCounter(counter, uint64_t{sector} * (kSectorSize / 16));
    DsiCrypto::CryptCtrDsi(keys_.key, DsiCrypto::Reverse(counter), out.data(), out.data(), out.size());
    return true;
}

bool DsiNand::VerifyDecryptedMbr() {
    Sector mbr{};
    if (!ReadDecryptedSector(0, mbr) || mbr[510] != 0x55 || mbr[511] != 0xAA) {
        return false;
    }
    auto word = [&](size_t at) {
        return uint32_t{mbr[at]} | (uint32_t{mbr[at + 1]} << 8) |
            (uint32_t{mbr[at + 2]} << 16) | (uint32_t{mbr[at + 3]} << 24);
    };
    bool populated = false;
    std::array<std::array<uint32_t, 2>, 4> ranges{};
    for (size_t i = 0; i < 4; ++i) {
        const size_t at = 446 + i * 16;
        const uint32_t start = word(at + 8), count = word(at + 12);
        if (mbr[at] != 0 && mbr[at] != 0x80) {
            return false;
        }
        if (mbr[at + 4] == 0) {
            if (start || count) {
                return false;
            }
            continue;
        }
        if (start == 0 || count == 0 || !InRange(start, count)) {
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if (ranges[j][1] && start < ranges[j][0] + ranges[j][1] && ranges[j][0] < start + count) {
                return false;
            }
        }
        ranges[i] = {start, count};
        populated = true;
    }
    return populated;
}

void DsiNand::SyncState(core::StateStream& s) {
    s.Tag("DNND");
    uint32_t sectors = sector_count_;
    auto cid = identity_ ? identity_->cid : DsiCrypto::Block{};
    auto console = identity_ ? identity_->console : DsiCrypto::ConsoleId{};
    const auto expected_cid = cid;
    const auto expected_console = console;
    s.Value(sectors); s.Value(cid); s.Value(console);
    s.Require(sectors == sector_count_ && cid == expected_cid && console == expected_console);
    std::vector<uint32_t> indices;
    if (!s.loading()) {
        for (const auto& entry : overlay_) indices.push_back(entry.first);
        std::sort(indices.begin(), indices.end());
    }
    s.Vector(indices);
    s.Require(indices.size() <= sector_count_ && std::is_sorted(indices.begin(), indices.end()) &&
        std::adjacent_find(indices.begin(), indices.end()) == indices.end());
    if (!s.ok()) return;
    if (s.loading()) overlay_.clear();
    for (uint32_t index : indices) {
        s.Require(index < sector_count_);
        if (!s.ok()) return;
        s.Value(overlay_[index]);
    }
}

} // namespace emugbds::inds
