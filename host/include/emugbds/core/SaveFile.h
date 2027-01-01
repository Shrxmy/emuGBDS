#pragma once

// File helpers shared by both cores.

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace emugbds::core {

constexpr size_t kMaxRomSize = 0x20000000u;    // the largest DS card, 512 MiB
constexpr size_t kMaxBiosSize = 0x8000u;       // a DS ARM9 BIOS dump with its mirror
constexpr size_t kMaxFirmwareSize = 0x80000u;  // GBATEK "DS Firmware": 128K to 512K

// Reads a whole file into one exactly-sized buffer (no growth while reading, so a 64 MiB
// ROM costs 64 MiB), padded with zeros to a multiple of `round_to` bytes. Empty files fail, and so
// do files over `largest` bytes, before any memory is taken for them.
bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out_bytes, std::string& error,
                   size_t round_to = 1u, size_t largest = kMaxRomSize);

// Writes save data without risking the old file: the bytes go to a temporary
// file next to `path`, which is flushed, closed, and then renamed over it.
bool WriteFileReplacing(const std::filesystem::path& path, const std::vector<uint8_t>& bytes, std::string& error);

// When the file was last written, seconds since 1970; 0 if it cannot be told.
int64_t FileTime(const std::filesystem::path& path);

// The largest save chip either console has (DS FLASH).
constexpr size_t kMaxSaveSize = 0x800000u;

// The <game>.sav behind a save chip: whether the chip has news for it, and how writing it went.
// The first write of a session puts the previous save into the vault (SaveVault.h), and so does the
// first write after a save state brought back another chip.
class BatteryFile {
public:
    BatteryFile() = default;
    explicit BatteryFile(std::filesystem::path path) : path_(std::move(path)) {}

    void Changed() noexcept {
        dirty_ = true;
        ++revision_;
    }
    // Writes `bytes` if they changed; false (with error) when that failed, and they stay unsaved.
    bool Flush(const std::vector<uint8_t>& bytes, std::string& error);
    // A save state put its own contents in the chip. The file keeps the newer progress until the game saves again;
    // that write happens only once the file is in the vault.
    void Rewound() noexcept {
        rewound_ = !path_.empty();
        archive_attempted_ = false;
    }
    // From now on changes stay in memory; the file is left as it is.
    void Detach() noexcept { path_.clear(); }

    const std::filesystem::path& path() const noexcept { return path_; } // empty when detached
    bool dirty() const noexcept { return dirty_; }
    bool rewound() const noexcept { return rewound_; } // the next write replaces progress the chip does not have
    bool archive_failed() const noexcept { return archive_failed_; }
    bool write_failed() const noexcept { return write_failed_; } // the last attempt; it is made again
    // Increments on every change, so callers can wait for writes to settle before flushing.
    uint64_t revision() const noexcept { return revision_; }

private:
    std::filesystem::path path_;
    uint64_t revision_ = 0;
    bool dirty_ = false;
    bool archive_attempted_ = false;
    bool archive_failed_ = false;
    bool write_failed_ = false;
    bool rewound_ = false;
};

// Tells emulator windows apart when they open the same save: only one can hold the lock on a path
// at a time. The OS releases it if the program dies.
class FileLock {
public:
    FileLock() = default;
    ~FileLock() { Release(); }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    bool Acquire(const std::filesystem::path& path) noexcept; // false: another holder has it
    void Release() noexcept;

private:
#ifdef _WIN32
    void* handle_ = nullptr;
#else
    int file_ = -1;
    std::filesystem::path path_;
#endif
};

// Whether two games keep their in-game save in the same file: Game.nds and Game.gba both have Game.sav.
bool SameSave(const std::filesystem::path& a, const std::filesystem::path& b);

// The save files one emulation run may write. Copies share the locks, and the last one lets go: keeping
// a copy while a game restarts means no other window can take its save in between.
class SaveLocks {
public:
    // Claims <game>.sav, or takes it over from `previous`. False: another window has it.
    bool Claim(const std::filesystem::path& save, const SaveLocks& previous);
    bool Holds(const std::filesystem::path& save) const;

private:
    std::map<std::filesystem::path, std::shared_ptr<FileLock>> locks_; // by lock file
};

} // namespace emugbds::core
