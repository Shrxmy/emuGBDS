#pragma once

// What the window wants from Windows that SDL does not offer.

#include "emugbds/frontend/UsageMonitor.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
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

// Note: Win32 hijacks the main thread inside DefWindowProc's modal loop whenever you
// drag the title bar or resize border. This timer hook keeps the game ticking & drawing
// so moving the window doesn't freeze your run haha. Call both on the window's thread.
void WatchSizeMove(SDL_Window* window, std::function<void()> on_enter, std::function<void()> on_tick,
                   std::function<void()> on_exit);
void UnwatchSizeMove(SDL_Window* window);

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

struct FileFilter {
    std::string name;    // e.g. "All supported ROMs"
    std::string pattern; // e.g. "*.gb;*.gbc;*.gba;*.nds"
};
enum class FileDialogResult { Picked, Cancelled, Unavailable };
// Opens the native OS file picker owned by `window`, starting in `initial_dir`.
// Writes `last_folder` with the folder the dialog ended on (even on Cancel) so the next open starts there.
FileDialogResult OpenNativeFileDialog(
    SDL_Window* window,
    const std::string& title,
    const std::filesystem::path& initial_dir,
    const std::vector<FileFilter>& filters,
    std::filesystem::path& chosen,
    std::filesystem::path* last_folder = nullptr);

} // namespace emugbds::frontend
