#pragma once

// Save Vault: the last few versions of a game's battery save, in <game>.sav.vault beside it.
// previous-1.sav is the newest. They are plain copies, so a player can also use them by hand.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace emugbds::core {

constexpr int kMinVaultSize = 1;
constexpr int kMaxVaultSize = 20;
constexpr int kDefaultVaultSize = 5;

// How many versions to keep, for the whole program. Extra ones go the next time a save is archived.
void SetVaultSize(int copies) noexcept;
int VaultSize() noexcept;

std::filesystem::path VaultFolder(const std::filesystem::path& save);

// Copies `save` into its vault as previous-1.sav and moves the older ones up. True as well when there
// is no save yet. The caller must own the save (FileLock on <game>.sav.lock).
bool ArchivePreviousSave(const std::filesystem::path& save);

struct VaultEntry {
    int number = 0; // the N of previous-N.sav
    std::filesystem::path path;
    int64_t time = 0; // when the game wrote it, seconds since 1970
    uint64_t size = 0;
};
// Newest first.
std::vector<VaultEntry> ListVault(const std::filesystem::path& save);

// Puts `bytes` in place of `save`, which goes into the vault first. On failure the save is as it was.
// Nothing else may have the save open: end the game that uses it, but keep its lock.
bool RestoreSave(const std::filesystem::path& save, const std::vector<uint8_t>& bytes, std::string& error);

} // namespace emugbds::core
