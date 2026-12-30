#include "emugbds/inds/DsiNandFs.h"
#include <algorithm>
#include <cstdio>
#include <utility>

namespace emugbds::inds {
namespace {
uint16_t Le16(const uint8_t* b) { return uint16_t(b[0]) | (uint16_t(b[1]) << 8); }
uint32_t Le32(const uint8_t* b) { return Le16(b) | (uint32_t(Le16(b + 2)) << 16); }
uint16_t Be16(const uint8_t* b) { return (uint16_t(b[0]) << 8) | b[1]; }
std::string Lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}
bool Fail(std::string& error, const char* message) { error = std::string("TWLN FAT16: ") + message; return false; }
}

bool DsiNandFs::Sector(uint32_t relative, DsiNand::Sector& bytes, std::string& error) {
    if (relative >= total_ || !nand_.ReadDecryptedSector(start_ + relative, bytes))
        return Fail(error, "sector outside volume or unreadable");
    ++sectors_read_;
    return true;
}

bool DsiNandFs::Mount(std::string& error) {
    mounted_ = false; fat_.clear(); sectors_read_ = 0; error.clear();
    DsiNand::Sector b{};
    if (!nand_.ReadDecryptedSector(0, b)) return Fail(error, "cannot read decrypted MBR (NAND identity required)");
    ++sectors_read_;
    if (b[510] != 0x55 || b[511] != 0xAA) return Fail(error, "invalid MBR signature");
    const uint8_t type = b[450];
    start_ = Le32(b.data() + 454); total_ = Le32(b.data() + 458);
    if ((type != 4 && type != 6 && type != 0x0E) || !start_ || !total_ ||
        start_ >= nand_.sector_count() || total_ > nand_.sector_count() - start_)
        return Fail(error, "partition zero is not a bounded FAT16 partition");
    if (!Sector(0, b, error)) return false;
    const uint32_t reserved = Le16(b.data() + 14), fats = b[16], fat_sectors = Le16(b.data() + 22);
    sectors_per_cluster_ = b[13]; root_entries_ = Le16(b.data() + 17);
    const uint32_t volume_sectors = Le16(b.data() + 19) ? Le16(b.data() + 19) : Le32(b.data() + 32);
    if (b[510] != 0x55 || b[511] != 0xAA || Le16(b.data() + 11) != 512 || !reserved || !fats ||
        !fat_sectors || !root_entries_ || !sectors_per_cluster_ || sectors_per_cluster_ > 128 ||
        (sectors_per_cluster_ & (sectors_per_cluster_ - 1)) || !volume_sectors || volume_sectors > total_)
        return Fail(error, "invalid or unsupported BPB");
    total_ = volume_sectors;
    root_ = reserved + fats * fat_sectors;
    data_ = root_ + (root_entries_ * 32 + 511) / 512;
    if (data_ >= total_) return Fail(error, "BPB metadata exceeds volume");
    clusters_ = (total_ - data_) / sectors_per_cluster_;
    if (clusters_ < 4085 || clusters_ >= 65525 || uint64_t(clusters_ + 2) * 2 > uint64_t(fat_sectors) * 512)
        return Fail(error, "cluster count or FAT capacity is not FAT16");
    fat_.resize(size_t(fat_sectors) * 512);
    for (uint32_t i = 0; i < fat_sectors; ++i) {
        if (!Sector(reserved + i, b, error)) return false;
        std::copy(b.begin(), b.end(), fat_.begin() + size_t(i) * 512);
    }
    mounted_ = true;
    return true;
}

bool DsiNandFs::Chain(uint16_t start, std::vector<uint16_t>& chain, std::string& error) const {
    chain.clear();
    std::vector<bool> seen(clusters_ + 2);
    uint32_t cluster = start;
    while (cluster < 0xFFF8) {
        if (cluster < 2 || cluster >= clusters_ + 2 || cluster >= 0xFFF0 || seen[cluster])
            return Fail(error, "invalid, reserved, bad or cyclic cluster chain");
        seen[cluster] = true;
        chain.push_back(static_cast<uint16_t>(cluster));
        cluster = Le16(fat_.data() + cluster * 2);
    }
    return !chain.empty() || Fail(error, "empty cluster chain");
}

bool DsiNandFs::Directory(uint16_t cluster, std::vector<Entry>& entries, std::string& error) {
    entries.clear();
    std::vector<uint16_t> chain;
    if (cluster && !Chain(cluster, chain, error)) return false;
    const uint32_t count = cluster ? static_cast<uint32_t>(chain.size()) * sectors_per_cluster_ : (root_entries_ * 32 + 511) / 512;
    DsiNand::Sector bytes{};
    for (uint32_t s = 0; s < count; ++s) {
        const uint32_t lba = cluster ? data_ + (chain[s / sectors_per_cluster_] - 2) * sectors_per_cluster_ + s % sectors_per_cluster_ : root_ + s;
        if (!Sector(lba, bytes, error)) return false;
        for (uint32_t at = 0; at < 512; at += 32) {
            if (!cluster && s * 16 + at / 32 >= root_entries_) return true;
            const uint8_t* e = bytes.data() + at;
            if (!e[0]) return true;
            if (e[0] == 0xE5 || (e[11] & 8) || (e[11] & 0xC0)) continue; // deleted, LFN, label, invalid
            std::string name(reinterpret_cast<const char*>(e), 8), ext(reinterpret_cast<const char*>(e + 8), 3);
            while (!name.empty() && name.back() == ' ') name.pop_back();
            while (!ext.empty() && ext.back() == ' ') ext.pop_back();
            if (!name.empty() && static_cast<uint8_t>(name[0]) == 5) name[0] = static_cast<char>(0xE5);
            if (!ext.empty()) name += "." + ext;
            if (name == "." || name == ".." || name.empty()) continue;
            if (entries.size() >= 65536) return Fail(error, "directory exceeds 65536-entry reader limit");
            entries.push_back({Lower(name), Le16(e + 26), Le32(e + 28), (e[11] & 16) != 0});
        }
    }
    return true;
}

bool DsiNandFs::Resolve(const std::string& path, Entry& entry, std::string& error) {
    error.clear();
    if (!mounted_) return Fail(error, "volume is not mounted");
    entry = {"/", 0, 0, true};
    size_t pos = 0;
    while (pos < path.size()) {
        if (path[pos] == '/') { ++pos; continue; }
        const size_t end = path.find('/', pos);
        const std::string part = Lower(path.substr(pos, end == std::string::npos ? end : end - pos));
        if (part == "." || part == "..") return Fail(error, "dot path components are unsupported");
        if (!entry.directory) return Fail(error, "path component is not a directory");
        std::vector<Entry> entries;
        if (!Directory(entry.cluster, entries, error)) return false;
        const auto found = std::find_if(entries.begin(), entries.end(), [&](const Entry& e) { return e.name == part; });
        if (found == entries.end()) return Fail(error, "path not found");
        entry = *found;
        if (entry.directory && entry.cluster < 2) return Fail(error, "subdirectory has invalid cluster");
        pos = end == std::string::npos ? path.size() : end;
    }
    return true;
}

bool DsiNandFs::ListDirectory(const std::string& path, std::vector<Entry>& entries, std::string& error) {
    entries.clear(); Entry entry;
    if (!Resolve(path, entry, error)) return false;
    if (!entry.directory) return Fail(error, "not a directory");
    return Directory(entry.cluster, entries, error);
}

bool DsiNandFs::ReadFile(const std::string& path, std::vector<uint8_t>& bytes, std::string& error, size_t limit) {
    bytes.clear(); Entry entry;
    if (!Resolve(path, entry, error)) return false;
    if (entry.directory) return Fail(error, "not a file");
    if (!entry.size) return true;
    // Direct-boot inputs never need unbounded host allocations from untrusted metadata.
    if (entry.size > 64u * 1024 * 1024) return Fail(error, "file exceeds 64 MiB reader limit");
    std::vector<uint16_t> chain;
    if (!Chain(entry.cluster, chain, error)) return false;
    if (uint64_t(chain.size()) * sectors_per_cluster_ * 512 < entry.size) return Fail(error, "truncated file chain");
    std::vector<uint8_t> result;
    const size_t wanted = std::min<size_t>(entry.size, limit);
    result.reserve(wanted);
    DsiNand::Sector sector{};
    for (uint16_t cluster : chain) for (unsigned s = 0; s < sectors_per_cluster_ && result.size() < wanted; ++s) {
        if (!Sector(data_ + (cluster - 2) * sectors_per_cluster_ + s, sector, error)) return false;
        const size_t n = std::min<size_t>(512, wanted - result.size());
        result.insert(result.end(), sector.begin(), sector.begin() + n);
    }
    bytes = std::move(result);
    return true;
}

bool DsiNandFs::FindLauncherContent(std::string& app_path, std::string& error) {
    app_path.clear();
    std::vector<Entry> titles;
    if (!ListDirectory("/title/00030017", titles, error)) return false;
    std::sort(titles.begin(), titles.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
    for (const Entry& title : titles) {
        if (!title.directory || title.name.size() != 8 || title.name.substr(0, 6) != "484e41" ||
            title.name.find_first_not_of("0123456789abcdef") != std::string::npos) continue;
        const std::string content = "/title/00030017/" + title.name + "/content/";
        return FindContent(content, app_path, error);
    }
    return Fail(error, "Launcher content not found");
}

bool DsiNandFs::FindTitleContent(uint64_t title_id, std::string& app_path, std::string& error) {
    char content[40];
    std::snprintf(content, sizeof(content), "/title/%08x/%08x/content/",
        static_cast<uint32_t>(title_id >> 32), static_cast<uint32_t>(title_id));
    return FindContent(content, app_path, error);
}

bool DsiNandFs::FindContent(const std::string& content, std::string& app_path, std::string& error) {
    app_path.clear();
    std::vector<Entry> files;
    if (!ListDirectory(content, files, error)) return false;
    const auto is_app = [](const Entry& e) { return !e.directory && e.name.size() == 12 &&
        e.name.substr(8) == ".app" && e.name.substr(0, 8).find_first_not_of("0123456789abcdef") == std::string::npos; };
    const auto tmd_entry = std::find_if(files.begin(), files.end(), [](const Entry& e) { return e.name == "title.tmd" && !e.directory; });
    if (tmd_entry != files.end()) {
        std::vector<uint8_t> tmd;
        if (!ReadFile(content + "title.tmd", tmd, error)) return false;
        if (tmd.size() < 0x1E4 || Be16(tmd.data() + 0x1DE) > (tmd.size() - 0x1E4) / 0x24)
            return Fail(error, "truncated TMD contents");
        const uint16_t boot_index = Be16(tmd.data() + 0x1E0);
        for (unsigned i = 0; i < Be16(tmd.data() + 0x1DE); ++i) {
            const uint8_t* record = tmd.data() + 0x1E4 + i * 0x24;
            if (Be16(record + 4) != boot_index) continue;
            char name[13];
            std::snprintf(name, sizeof(name), "%02x%02x%02x%02x.app", record[0], record[1], record[2], record[3]);
            const auto app = std::find_if(files.begin(), files.end(), [&](const Entry& e) { return is_app(e) && e.name == name; });
            if (app == files.end()) return Fail(error, "TMD boot content is missing");
            app_path = content + name; error.clear(); return true;
        }
        return Fail(error, "TMD has no boot content index");
    }
    std::sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
    const auto app = std::find_if(files.begin(), files.end(), is_app);
    if (app != files.end()) { app_path = content + app->name; error.clear(); return true; }
    return Fail(error, "Title content not found");
}

bool DsiNandFs::ReadHardwareInfo(std::vector<uint8_t>& normal, std::vector<uint8_t>& serial, std::string& error) {
    normal.clear(); serial.clear();
    std::vector<Entry> root;
    if (!ListDirectory("/", root, error)) return false;
    if (std::none_of(root.begin(), root.end(), [](const Entry& e) { return e.name == "sys" && e.directory; })) return true;
    std::vector<Entry> entries;
    if (!ListDirectory("/sys", entries, error)) return false;
    for (const Entry& entry : entries) if (entry.name == "hwinfo_n.dat" || entry.name == "hwinfo_s.dat") {
        if (entry.size > 0x4000) return Fail(error, "HWINFO exceeds expected size");
        if (!ReadFile("/sys/" + entry.name, entry.name == "hwinfo_n.dat" ? normal : serial, error)) return false;
    }
    return true;
}

bool DsiNandFs::ReadSystemSettings(std::vector<uint8_t>& twlcfg, std::string& error) {
    twlcfg.clear();
    std::vector<Entry> root;
    if (!ListDirectory("/", root, error)) return false;
    if (std::none_of(root.begin(), root.end(), [](const Entry& e) { return e.name == "shared1" && e.directory; })) return true;
    std::vector<Entry> entries;
    if (!ListDirectory("/shared1", entries, error)) return false;
    std::vector<uint8_t> cfg0, cfg1;
    for (const Entry& entry : entries) {
        if (entry.name == "twlcfg0.dat" || entry.name == "twlcfg1.dat") {
            if (entry.size > 0x4000) return Fail(error, "TWLCFG exceeds expected size");
            if (!ReadFile("/shared1/" + entry.name, entry.name == "twlcfg0.dat" ? cfg0 : cfg1, error)) return false;
        }
    }
    const bool valid0 = cfg0.size() >= 0x1B0 && cfg0[0x88] != 0;
    const bool valid1 = cfg1.size() >= 0x1B0 && cfg1[0x88] != 0;
    if (valid0 && valid1) {
        // GBATEK TWLCFGn.dat: byte 0x89 is the wrap-around update counter.
        const uint8_t diff = static_cast<uint8_t>(cfg1[0x89] - cfg0[0x89]);
        twlcfg = (diff > 0 && diff < 0x80) ? std::move(cfg1) : std::move(cfg0);
    } else if (valid0) {
        twlcfg = std::move(cfg0);
    } else if (valid1) {
        twlcfg = std::move(cfg1);
    }
    return true;
}
} // namespace emugbds::inds
