#pragma once

// The time the emulated clock chips show: the PC's local time, or a set one, so that a scripted run
// plays the same way on every PC and every day.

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

} // namespace emugbds::core
