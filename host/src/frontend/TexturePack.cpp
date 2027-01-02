#include "TexturePack.h"

#include "emugbds/frontend/Text.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <system_error>
#include <unordered_map>

namespace emugbds::frontend {
namespace {

constexpr int kMaxSide = 4096;               // four times the largest DS texture
constexpr size_t kMaxBytes = size_t{1} << 30; // decoded, for one game; the textures after that stay the game's own

using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;

// Looks at a PNG's or BMP's own word on its size before anything is decoded: a tiny file can claim gigabytes.
bool SizeAllowed(const std::filesystem::path& path) {
    std::array<uint8_t, 26> head{};
    std::ifstream input(path, std::ios::binary);
    if (!input.read(reinterpret_cast<char*>(head.data()), head.size())) {
        return false;
    }
    const auto number = [&head](size_t at, bool big_endian) {
        uint32_t value = 0u;
        for (size_t i = 0u; i < 4u; ++i) {
            value |= static_cast<uint32_t>(head[at + i]) << (8u * (big_endian ? 3u - i : i));
        }
        return static_cast<int32_t>(value);
    };
    const bool png = head[0] == 0x89u;
    if (!png && (head[0] != 'B' || head[1] != 'M')) {
        return false;
    }
    const int64_t width = number(png ? 16u : 18u, png);
    const int64_t height = std::abs(int64_t{number(png ? 20u : 22u, png)}); // a BMP with the top line first has it negative
    return width > 0 && height > 0 && width <= kMaxSide && height <= kMaxSide;
}

} // namespace

inds::TextureLoader LoadTexturesFrom(const std::filesystem::path& folder) {
    std::unordered_map<uint64_t, std::filesystem::path> files;
    std::error_code error;
    for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error)) {
        const auto name = entry->path().filename();
        if (std::any_of(name.native().begin(), name.native().end(), [](auto c) { return c > 0x7F; })) {
            continue; // no hash, and u8string throws on half a surrogate pair
        }
        const std::string stem = entry->path().stem().u8string();
        const std::string extension = Lower(entry->path().extension().u8string());
        uint64_t hash = 0u;
        const auto parsed = std::from_chars(stem.data(), stem.data() + stem.size(), hash, 16);
        if (stem.size() != 16u || parsed.ec != std::errc{} || parsed.ptr != stem.data() + stem.size()) {
            continue;
        }
        if (extension == ".png") {
            files[hash] = entry->path();
        } else if (extension == ".bmp") {
            files.try_emplace(hash, entry->path()); // a PNG goes first
        }
    }
    if (files.empty()) {
        return {};
    }
    return [files = std::move(files), left = kMaxBytes](uint64_t hash, inds::TextureImage& out) mutable {
        const auto file = files.find(hash);
        if (file == files.end()) {
            return false;
        }
        const Surface read(SizeAllowed(file->second) ? SDL_LoadSurface(file->second.u8string().c_str()) : nullptr, &SDL_DestroySurface);
        if (!read || read->w <= 0 || read->h <= 0 || read->w > kMaxSide || read->h > kMaxSide) {
            return false;
        }
        const size_t row = static_cast<size_t>(read->w) * 4u;
        const size_t bytes = row * static_cast<size_t>(read->h);
        const Surface rgba(bytes <= left ? SDL_ConvertSurface(read.get(), SDL_PIXELFORMAT_RGBA32) : nullptr, &SDL_DestroySurface);
        if (!rgba) {
            return false;
        }
        out.width = static_cast<uint32_t>(rgba->w);
        out.height = static_cast<uint32_t>(rgba->h);
        out.rgba.resize(bytes);
        for (size_t y = 0u; y < out.height; ++y) {
            std::memcpy(out.rgba.data() + y * row, static_cast<const uint8_t*>(rgba->pixels) + y * static_cast<size_t>(rgba->pitch), row);
        }
        left -= bytes;
        return true;
    };
}

inds::TextureDumper DumpTexturesTo(const std::filesystem::path& folder) {
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (!std::filesystem::is_directory(folder, error)) {
        return {};
    }
    return [folder](uint64_t hash, const inds::TextureImage& original) {
        char name[24];
        std::snprintf(name, sizeof(name), "%016llx.png", static_cast<unsigned long long>(hash));
        const std::filesystem::path path = folder / name;
        std::error_code ignored;
        if (std::filesystem::exists(path, ignored)) {
            return;
        }
        const int width = static_cast<int>(original.width);
        const Surface surface(SDL_CreateSurfaceFrom(width, static_cast<int>(original.height), SDL_PIXELFORMAT_RGBA32,
            const_cast<uint8_t*>(original.rgba.data()), width * 4), &SDL_DestroySurface); // only read by SDL_SavePNG
        if (surface && !SDL_SavePNG(surface.get(), path.u8string().c_str())) {
            std::filesystem::remove(path, ignored); // half a file would never be written again
        }
    };
}

bool LoadCustomIcon(const std::filesystem::path& path, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba) {
    constexpr int kMaxIconSide = 512;
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || !SizeAllowed(path)) {
        return false;
    }
    const Surface read(SDL_LoadSurface(path.u8string().c_str()), &SDL_DestroySurface);
    if (!read || read->w <= 0 || read->h <= 0 || read->w > kMaxIconSide || read->h > kMaxIconSide) {
        return false;
    }
    const Surface converted(SDL_ConvertSurface(read.get(), SDL_PIXELFORMAT_RGBA32), &SDL_DestroySurface);
    if (!converted) {
        return false;
    }
    width = static_cast<uint32_t>(converted->w);
    height = static_cast<uint32_t>(converted->h);
    const size_t row = static_cast<size_t>(width) * 4u;
    rgba.resize(row * static_cast<size_t>(height));
    for (size_t y = 0u; y < height; ++y) {
        std::memcpy(rgba.data() + y * row,
            static_cast<const uint8_t*>(converted->pixels) + y * static_cast<size_t>(converted->pitch), row);
    }
    return true;
}

} // namespace emugbds::frontend
