#pragma once

// What the window wants from Windows that SDL does not offer.

#include <cstdint>
#include <filesystem>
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

bool SystemUsesLightTheme(); // Settings > Personalization > Colors, for apps
bool AnimationsEnabled();    // Settings > Accessibility > Visual effects
void SetDarkTitleBar(SDL_Window* window, bool dark);

// Opens `path`'s folder in Explorer with it selected, or a folder itself. False if that is not possible.
bool ShowInFolder(const std::filesystem::path& path);

} // namespace emugbds::frontend
