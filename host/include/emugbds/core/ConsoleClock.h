#pragma once

// The time the emulated clock chips show: the PC's local time, or a set one, so that a scripted run
// plays the same way on every PC and every day.

#include <cstdint>
#include <ctime>

namespace emugbds::core {

inline std::time_t fixed_console_time = 0; // 0 = follow the PC; else read as UTC, so time zones do not matter

inline std::tm ConsoleLocalTime() noexcept {
    std::tm local{};
    const bool fixed = fixed_console_time != 0;
    const std::time_t now = fixed ? fixed_console_time : std::time(nullptr);
#ifdef _WIN32
    fixed ? gmtime_s(&local, &now) : localtime_s(&local, &now);
#else
    fixed ? gmtime_r(&now, &local) : localtime_r(&now, &local);
#endif
    return local;
}

// A date and time as seconds, without any time zone, and back: for clock chips that games can set.
inline int64_t CivilSeconds(std::tm time) noexcept {
#ifdef _WIN32
    return _mkgmtime(&time);
#else
    return timegm(&time);
#endif
}

inline std::tm CivilTime(int64_t seconds) noexcept {
    std::tm time{};
    const std::time_t value = static_cast<std::time_t>(seconds);
#ifdef _WIN32
    gmtime_s(&time, &value);
#else
    gmtime_r(&value, &time);
#endif
    return time;
}

} // namespace emugbds::core
