#pragma once

#include "emugbds/inds/Gpu3d.h"

#include <cstdint>
#include <filesystem>
#include <vector>

namespace emugbds::frontend {

// Replacement textures for one DS game: <hash>.png or .bmp in `folder`. Empty when there are none.
inds::TextureLoader LoadTexturesFrom(const std::filesystem::path& folder);
// Writes each texture to <hash>.png in `folder`, unless that file is there. Empty when the folder cannot be made.
inds::TextureDumper DumpTexturesTo(const std::filesystem::path& folder);
// Loads a custom Start page icon (.png or .bmp, up to 512x512) into tightly packed RGBA32 pixels.
bool LoadCustomIcon(const std::filesystem::path& path, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba);

} // namespace emugbds::frontend
