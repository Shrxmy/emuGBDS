#include "emugbds/core/SaveVault.h"

#include "emugbds/core/SaveFile.h"

#include <algorithm>
#include <atomic>
#include <system_error>

namespace emugbds::core {
namespace {

namespace fs = std::filesystem;

std::atomic<int> g_vault_size{kDefaultVaultSize};

fs::path Slot(const fs::path& vault, int number) {
    return vault / ("previous-" + std::to_string(number) + ".sav");
}

} // namespace

void SetVaultSize(int copies) noexcept { g_vault_size = std::clamp(copies, kMinVaultSize, kMaxVaultSize); }

int VaultSize() noexcept { return g_vault_size; }


fs::path VaultFolder(const fs::path& save) {
    fs::path vault = save;
    vault += ".vault";
    return vault;
}


bool ArchivePreviousSave(const fs::path& save) {
    std::error_code ec;
    if (!fs::exists(save, ec)) {
        return !ec;
    }
    const fs::path vault = VaultFolder(save);
    fs::create_directory(vault, ec);
    if (ec || fs::is_symlink(vault, ec) || ec) {
        return false;
    }

    // The older copies only move once the new one is there in full.
    const fs::path pending = vault / "pending.sav";
    if (!fs::copy_file(save, pending, fs::copy_options::overwrite_existing, ec)) {
        return false;
    }
    const int keep = VaultSize();
    int free = 1; // the copies up to the first gap move up; with no gap the oldest is replaced
    while (free < keep && fs::exists(Slot(vault, free), ec)) {
        ++free;
    }
    ec.clear();
    for (int number = free - 1; number >= 1 && !ec; --number) {
        fs::rename(Slot(vault, number), Slot(vault, number + 1), ec);
    }
    if (!ec) {
        fs::rename(pending, Slot(vault, 1), ec);
    }
    if (ec) {
        std::error_code ignored;
        fs::remove(pending, ignored);
        return false;
    }
    for (int number = keep + 1; number <= kMaxVaultSize; ++number) {
        fs::remove(Slot(vault, number), ec); // after the setting was lowered; failing is harmless
    }
    return true;
}


std::vector<VaultEntry> ListVault(const fs::path& save) {
    std::vector<VaultEntry> entries;
    for (int number = 1; number <= kMaxVaultSize; ++number) {
        VaultEntry entry;
        entry.number = number;
        entry.path = Slot(VaultFolder(save), number);
        std::error_code ec;
        if (!fs::is_regular_file(entry.path, ec)) {
            continue;
        }
        entry.time = FileTime(entry.path);
        entry.size = fs::file_size(entry.path, ec);
        entry.size = ec ? 0u : entry.size;
        entries.push_back(std::move(entry));
    }
    return entries;
}


bool RestoreSave(const fs::path& save, const std::vector<uint8_t>& bytes, std::string& error) {
    if (bytes.empty()) {
        error = "The backup is empty";
        return false;
    }
    if (!ArchivePreviousSave(save)) {
        error = "The current save could not be copied to " + VaultFolder(save).u8string() +
            ", so it was left alone. Check free space and write access there";
        return false;
    }
    if (!WriteFileReplacing(save, bytes, error)) {
        return false;
    }
    std::vector<uint8_t> written;
    if (!ReadWholeFile(save, written, error)) {
        return false;
    }
    if (written != bytes) {
        error = "The restored save does not read back as it was written; your previous save is previous-1.sav in " +
            VaultFolder(save).u8string();
        return false;
    }
    return true;
}

} // namespace emugbds::core
