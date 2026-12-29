#pragma once

// The time of a battery-backed clock chip (the DS's and the GBA cartridges'). It runs with the PC's; what a program sets is
// kept as the distance between the two, in a small file for the next session, as the battery would.

#include <array>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <string>

namespace emugbds::core {

class StateStream;

class SettableClock {
public:
    // Year, month, day, day of week (0 = Monday), hour, minute, second in BCD: the registers of both chips.
    using Registers = std::array<uint8_t, 7>;

    // A chip whose battery kept what is in `path`, or a new one that shows the PC's time. Returns the control register that
    // was kept with it, or `control`.
    uint8_t Load(const std::filesystem::path& path, uint8_t control = 0u);
    // Writes the file if anything has been set.
    bool Flush(std::string& error, uint8_t control = 0u);
    void DetachFile() noexcept { path_.clear(); }
    bool changed() const noexcept { return changed_ && !path_.empty(); }
    void MarkChanged() noexcept { changed_ = true; }
    std::tm Now() const noexcept;
    int64_t Seconds() const noexcept; // the same moment as CivilSeconds counts
    // The hour comes with `pm` from noon on, in 24-hour mode too, where setting it takes no notice of the flag.
    Registers Read(bool hours24, uint8_t pm) const noexcept { return ReadAt(Seconds(), hours24, pm); }
    Registers ReadAt(int64_t seconds, bool hours24, uint8_t pm) const noexcept;
    void Write(const Registers& registers, bool with_date, bool hours24, uint8_t pm) noexcept;
    void Reset() noexcept; // 2000-01-01, a Monday as far as the chip knows
    void FollowPc() noexcept { offset_ = 0; weekday_shift_ = 0u; }
    // A loaded state brings its own time. The file keeps the newest one until the program sets the clock again.
    void SyncState(StateStream& s);

private:
    void Set(const std::tm& time) noexcept;

    int64_t offset_ = 0;         // seconds this clock is ahead of the PC's
    uint8_t weekday_shift_ = 0u; // the day of the week is a counter of its own, which may be set to anything
    bool changed_ = false;       // the file is older than the chip
    std::filesystem::path path_;
};

} // namespace emugbds::core
