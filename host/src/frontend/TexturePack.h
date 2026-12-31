#pragma once

#include "emugbds/inds/Gpu3d.h"

#include <filesystem>

namespace emugbds::frontend {

// Replacement textures for one DS game: <hash>.png or .bmp in `folder`. Empty when there are none.
inds::TextureLoader LoadTexturesFrom(const std::filesystem::path& folder);
// Writes each texture to <hash>.png in `folder`, unless that file is there. Empty when the folder cannot be made.
inds::TextureDumper DumpTexturesTo(const std::filesystem::path& folder);

} // namespace emugbds::frontend
