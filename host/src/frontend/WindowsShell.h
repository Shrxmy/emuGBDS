#pragma once

// What the window wants from Windows that SDL does not offer.

#include "emugbds/frontend/UsageMonitor.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct SDL_Window;

namespace emugbds::frontend {

// The icon in the executable (app.rc), size x size RGBA from the top left. Empty if there is none.
std::vector<uint8_t> LoadAppIcon(int size);

// Takes file drops over from SDL: a drop still arrives as SDL_DROPFILE, and FileDragOver() says whether
// files are over the window right now (a change pushes an SDL_USEREVENT, to wake a sleeping loop).
// Where this fails, SDL's own drops go on working. Call both on the window's thread.
void WatchFileDrags(SDL_Window* window);
void UnwatchFileDrags(SDL_Window* window);
bool FileDragOver() noexcept;

// Hands out what Windows sent to the calling thread's own windows.
void PumpThreadMessages();

// Wakes one thread unless another puts it off again in time, which costs no thread switch.
class Alarm {
public:
    Alarm();
    ~Alarm();
    Alarm(const Alarm&) = delete;
    Alarm& operator=(const Alarm&) = delete;
    void Set(std::chrono::milliseconds from_now) noexcept; // in place of the time set before
    void Wait() noexcept; // until it goes off, or a little for nothing where the system has no such thing

private:
    void* timer_ = nullptr;
};

// Tells computing from waiting: OnCpu is the share of the time between two readings that the calling thread ran.
struct CpuClock {
    uint64_t thread = 0u;
    uint64_t all = 0u;
};
CpuClock ReadCpuClock() noexcept;
inline double OnCpu(const CpuClock& begin, const CpuClock& end) noexcept {
    return end.all > begin.all ? static_cast<double>(end.thread - begin.thread) / static_cast<double>(end.all - begin.all) : 0.0;
}

ProcessUsage ReadProcessUsage() noexcept;

bool SystemUsesLightTheme(); // Settings > Personalization > Colors, for apps
bool AnimationsEnabled();    // Settings > Accessibility > Visual effects
void SetDarkTitleBar(SDL_Window* window, bool dark);

// Opens `path`'s folder in Explorer with it selected, or a folder itself. False if that is not possible.
bool ShowInFolder(const std::filesystem::path& path);
bool OpenWebPage(const std::string& url); // in the browser
// Opens or closes the optional Windows debug console window (no-op on consoles we did not create).
void SetConsoleVisible(bool show);

} // namespace emugbds::frontend
