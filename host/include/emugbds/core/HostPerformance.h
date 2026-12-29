#pragma once

namespace emugbds::core {

// Asks the OS to run the calling thread at full speed: on Windows it opts the process out of power
// throttling (EcoQoS) and, on hybrid CPUs, keeps the thread on the performance cores, where the
// emulator runs about 25% faster than when it is moved to efficiency cores. Does nothing elsewhere.
// Windows 11 also rounds the sleeps of a process up to 15.6 ms while its windows are minimized or covered and it plays
// no sound; it opts out of that too, or such a game runs at about 54 fps instead of 60.
void PreferPerformanceCores() noexcept;

} // namespace emugbds::core
