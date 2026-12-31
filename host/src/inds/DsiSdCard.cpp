#include "emugbds/inds/DsiSdCard.h"
#include "emugbds/core/StateStream.h"
#include <algorithm>
#include <cstring>
#include <vector>
namespace emugbds::inds {
void DsiSdCard::Close() {
    base_.close(); base_.clear(); sectors_ = 0; identity_ = 0; overlay_.clear();
    path_.clear(); dirty_.clear(); original_.clear();
}
void DsiSdCard::Create() {
    Close();
    sectors_ = 131072; // 64 MiB, one sector/cluster keeps this above the FAT32 threshold.
    constexpr uint32_t start = 2048, total = 131072 - start, fat = 1009;
    constexpr uint32_t clusters = total - 32 - 2 * fat;
    auto put = [](Sector& b, unsigned at, uint32_t v, unsigned n = 4) {
        for (unsigned i = 0; i < n; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
    };
    auto signature = [](Sector& b) { b[510] = 0x55; b[511] = 0xAA; };
    auto& mbr = overlay_[0];
    mbr[450] = 0x0C; mbr[447] = mbr[451] = 0xFE;
    mbr[448] = mbr[449] = mbr[452] = mbr[453] = 0xFF;
    put(mbr, 454, start); put(mbr, 458, total); signature(mbr);
    Sector boot{};
    boot[0] = 0xEB; boot[1] = 0x58; boot[2] = 0x90;
    std::memcpy(boot.data() + 3, "EMUGBDS ", 8);
    put(boot, 11, 512, 2); boot[13] = 1; put(boot, 14, 32, 2); boot[16] = 2;
    boot[21] = 0xF8; put(boot, 24, 63, 2); put(boot, 26, 255, 2);
    put(boot, 28, start); put(boot, 32, total); put(boot, 36, fat);
    put(boot, 44, 2); put(boot, 48, 1, 2); put(boot, 50, 6, 2);
    boot[64] = 0x80; boot[66] = 0x29; put(boot, 67, 0x45474244);
    std::memcpy(boot.data() + 71, "EMUGBDS SD ", 11);
    std::memcpy(boot.data() + 82, "FAT32   ", 8); signature(boot);
    overlay_[start] = overlay_[start + 6] = boot;
    Sector info{};
    put(info, 0, 0x41615252); put(info, 484, 0x61417272);
    put(info, 488, clusters - 1); put(info, 492, 3); put(info, 508, 0xAA550000);
    overlay_[start + 1] = overlay_[start + 7] = info;
    Sector table{};
    put(table, 0, 0x0FFFFFF8); put(table, 4, 0xFFFFFFFF); put(table, 8, 0x0FFFFFFF);
    overlay_[start + 32] = overlay_[start + 32 + fat] = table;
    // Cluster 2 is an empty root directory; all unspecified sectors read as zero.
}
bool DsiSdCard::Open(const std::filesystem::path& path, std::string& error, bool write_back) {
    Close(); error.clear();
    base_.open(path, std::ios::binary | std::ios::in);
    if (!base_) { error = "Cannot open DSi SD image for reading"; return false; }
    base_.seekg(0, std::ios::end);
    const auto end = base_.tellg();
    const uint64_t bytes = end < 0 ? 0 : static_cast<uint64_t>(end);
    // CSD v2 represents capacity in 512 KiB units, up to 32 GiB for SDHC.
    if (!bytes || bytes % (512 * 1024) || bytes > (uint64_t{32} << 30)) {
        Close(); error = "DSi SDHC image size must be a multiple of 512 KiB, up to 32 GiB"; return false;
    }
    sectors_ = static_cast<uint32_t>(bytes / 512);
    // Bind states to the complete immutable base, even when two images share a BPB.
    base_.seekg(0); identity_ = 14695981039346656037ull;
    std::array<char, 65536> buffer{};
    while (base_.read(buffer.data(), buffer.size()) || base_.gcount()) {
        for (std::streamsize i = 0; i < base_.gcount(); ++i) {
            identity_ ^= static_cast<uint8_t>(buffer[static_cast<size_t>(i)]); identity_ *= 1099511628211ull;
        }
    }
    if (!base_.eof()) { Close(); error = "Cannot read DSi SD image"; return false; }
    base_.clear();
    if (write_back) path_ = path;
    return true;
}
// shortcut: sectors are written in place, so a power cut in the middle can leave a half-updated card; a journal file
// beside the image would close that gap.
bool DsiSdCard::Flush(std::string& error) {
    if (path_.empty() || dirty_.empty()) return true;
    std::fstream file(path_, std::ios::binary | std::ios::in | std::ios::out);
    file.seekg(0, std::ios::end);
    if (!file || static_cast<uint64_t>(file.tellg()) != uint64_t{sectors_} * 512) {
        error = "The SD image " + path_.u8string() + " cannot be written, or is not the file that was opened";
        return false;
    }
    for (const uint32_t sector : dirty_) {
        const auto changed = overlay_.find(sector);
        const Sector& wanted = changed != overlay_.end() ? changed->second : original_.at(sector);
        const auto at = static_cast<std::streamoff>(uint64_t{sector} * 512);
        Sector now;
        file.seekg(at);
        if (!file.read(reinterpret_cast<char*>(now.data()), now.size())) break;
        if (now == wanted) continue;
        original_.emplace(sector, now);
        file.seekp(at);
        if (!file.write(reinterpret_cast<const char*>(wanted.data()), wanted.size())) break;
    }
    file.close(); // sets failbit too when the last bytes do not fit
    if (!file) { error = "Could not write the SD image " + path_.u8string(); return false; }
    dirty_.clear();
    return true;
}
bool DsiSdCard::InRange(uint32_t sector, uint32_t count) const {
    return sectors_ && sector <= sectors_ && count <= sectors_ - sector;
}
bool DsiSdCard::ReadSectors(uint32_t sector, uint32_t count, uint8_t* out) {
    if (!InRange(sector, count) || (count && !out)) return false;
    for (uint32_t i = 0; i < count; ++i, out += 512) {
        const auto found = overlay_.find(sector + i);
        const auto original = original_.find(sector + i);
        if (found != overlay_.end()) std::copy(found->second.begin(), found->second.end(), out);
        else if (original != original_.end()) std::copy(original->second.begin(), original->second.end(), out);
        else if (base_.is_open()) {
            base_.clear(); base_.seekg(static_cast<std::streamoff>(uint64_t{sector + i} * 512));
            if (!base_.read(reinterpret_cast<char*>(out), 512)) return false;
        } else std::fill_n(out, 512, 0);
    }
    return true;
}
bool DsiSdCard::WriteSectors(uint32_t sector, uint32_t count, const uint8_t* in) {
    if (!InRange(sector, count) || (count && !in)) return false;
    for (uint32_t i = 0; i < count; ++i, in += 512) {
        std::copy_n(in, 512, overlay_[sector + i].begin());
        if (!path_.empty()) dirty_.insert(sector + i);
    }
    return true;
}
void DsiSdCard::SyncState(core::StateStream& s) {
    s.Tag("DSDC");
    uint32_t sectors = sectors_; uint64_t identity = identity_;
    s.Value(sectors); s.Value(identity);
    s.Require(sectors == sectors_ && identity == identity_);
    std::vector<uint32_t> indices;
    if (!s.loading()) { for (const auto& e : overlay_) indices.push_back(e.first); std::sort(indices.begin(), indices.end()); }
    s.Vector(indices);
    s.Require(indices.size() <= sectors_ && std::is_sorted(indices.begin(), indices.end()) &&
        std::adjacent_find(indices.begin(), indices.end()) == indices.end());
    if (!s.ok()) return;
    if (s.loading()) { overlay_.clear(); dirty_.clear(); }
    for (uint32_t index : indices) {
        s.Require(index < sectors_); if (!s.ok()) return;
        s.Value(overlay_[index]);
    }
    if (s.loading() && !path_.empty()) { // the image has to follow the state, also where it takes a write back
        for (const auto& e : overlay_) dirty_.insert(e.first);
        for (const auto& e : original_) dirty_.insert(e.first);
    }
}
}
