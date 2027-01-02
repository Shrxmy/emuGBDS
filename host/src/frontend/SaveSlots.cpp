#include "emugbds/frontend/SaveSlots.h"

#include "emugbds/core/SaveFile.h"

#include <array>
#include <cstring>
#include <fstream>
#include <system_error>

namespace emugbds::frontend {
namespace {

constexpr std::array<char, 8> kMagic = {'E', 'G', 'S', 'L', 'O', 'T', '0', '1'};
constexpr uint32_t kMaxPicture = 1024u;

struct Footer {
    uint64_t state_size = 0;
    int64_t time = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t name_size = 0;
    uint32_t played = 0; // 0.5 wrote zero here and ignores it
    std::array<char, 8> magic = kMagic;
};
static_assert(sizeof(Footer) == 40u, "part of the file format");

uint64_t PictureBytes(const Footer& footer) {
    return static_cast<uint64_t>(footer.width) * footer.height * sizeof(uint32_t);
}

// Whether the last bytes of a file of `file_size` are a footer that describes the whole file.
bool ValidFooter(const Footer& footer, uint64_t file_size) {
    return footer.magic == kMagic && footer.width <= kMaxPicture && footer.height <= kMaxPicture &&
        footer.name_size <= kMaxSlotName && footer.state_size <= file_size &&
        footer.state_size + PictureBytes(footer) + footer.name_size + sizeof(Footer) == file_size;
}

} // namespace

std::filesystem::path SlotPath(const std::filesystem::path& first, int slot) {
    if (slot <= 1) {
        return first;
    }
    std::filesystem::path path = first;
    path.replace_extension(); // the hash before it has no dot, so only ".state" goes
    path += "-slot" + std::to_string(slot) + ".state";
    return path;
}


void SetSlotPicture(SlotInfo& info, const uint32_t* pixels, uint32_t width, uint32_t height) {
    info.width = width / 2u;
    info.height = height / 2u;
    info.pixels.resize(static_cast<size_t>(info.width) * info.height);
    for (uint32_t y = 0; y < info.height; ++y) {
        const uint32_t* row = pixels + static_cast<size_t>(y) * 2u * width;
        for (uint32_t x = 0; x < info.width; ++x) {
            const std::array<uint32_t, 4> block = {row[x * 2u], row[x * 2u + 1u], row[width + x * 2u], row[width + x * 2u + 1u]};
            uint32_t even = 0u; // two channels at a time: a sum of four bytes needs only ten bits
            uint32_t odd = 0u;
            for (const uint32_t pixel : block) {
                even += pixel & 0x00FF00FFu;
                odd += (pixel >> 8u) & 0x00FF00FFu;
            }
            info.pixels[static_cast<size_t>(y) * info.width + x] =
                ((even >> 2u) & 0x00FF00FFu) | (((odd >> 2u) & 0x00FF00FFu) << 8u) | 0xFF000000u;
        }
    }
}


SlotInfo ReadSlotInfo(const std::filesystem::path& path) {
    SlotInfo info;
    std::error_code size_error;
    const uintmax_t size = std::filesystem::file_size(path, size_error);
    std::ifstream input(path, std::ios::binary);
    if (size_error || !input.is_open()) {
        return info;
    }
    info.used = true;
    Footer footer;
    if (size >= sizeof(Footer)) {
        input.seekg(static_cast<std::streamoff>(size - sizeof(Footer)));
        input.read(reinterpret_cast<char*>(&footer), sizeof(Footer));
    }
    if (size < sizeof(Footer) || !input || !ValidFooter(footer, size)) {
        info.time = core::FileTime(path); // a 0.4.0 state
        return info;
    }
    info.time = footer.time;
    info.played = footer.played;
    info.pixels.resize(static_cast<size_t>(footer.width) * footer.height);
    info.name.resize(footer.name_size);
    input.seekg(static_cast<std::streamoff>(footer.state_size));
    input.read(reinterpret_cast<char*>(info.pixels.data()), static_cast<std::streamsize>(PictureBytes(footer)));
    input.read(info.name.data(), static_cast<std::streamsize>(info.name.size()));
    if (input && !info.pixels.empty()) {
        info.width = footer.width;
        info.height = footer.height;
    } else {
        info.pixels.clear();
    }
    return info;
}


constexpr size_t kMaxSlotStateFileBytes = 0x8000000u; // 128 MiB: fits DSi RAM + a full dirty 64 MiB virtual SD

bool ReadSlotState(const std::filesystem::path& path, std::vector<uint8_t>& state, std::string& error) {
    if (!core::ReadWholeFile(path, state, error, 1u, kMaxSlotStateFileBytes)) {
        return false;
    }
    if (state.size() >= sizeof(Footer)) {
        Footer footer;
        std::memcpy(&footer, state.data() + state.size() - sizeof(Footer), sizeof(Footer));
        if (ValidFooter(footer, state.size())) {
            state.resize(static_cast<size_t>(footer.state_size));
        }
    }
    return true; // the state has its own checksum, which the core checks
}


bool WriteSlot(const std::filesystem::path& path, std::vector<uint8_t> state, const SlotInfo& info, std::string& error) {
    Footer footer;
    footer.state_size = state.size();
    footer.time = info.time;
    footer.played = info.played;
    footer.width = info.width;
    footer.height = info.height;
    std::string name = info.name;
    if (name.size() > kMaxSlotName) {
        size_t end = kMaxSlotName;
        while (end > 0u && (static_cast<unsigned char>(name[end]) & 0xC0u) == 0x80u) {
            --end; // not through the middle of a UTF-8 character
        }
        name.resize(end);
    }
    footer.name_size = static_cast<uint32_t>(name.size());
    const auto append = [&state](const void* data, size_t size) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        state.insert(state.end(), bytes, bytes + size);
    };
    append(info.pixels.data(), info.pixels.size() * sizeof(uint32_t));
    append(name.data(), name.size());
    append(&footer, sizeof(footer));
    if (state.size() > kMaxSlotStateFileBytes) {
        error = "Save state is too large to save";
        return false;
    }
    return core::WriteFileReplacing(path, state, error);
}


bool RenameSlot(const std::filesystem::path& path, const std::string& name, std::string& error) {
    SlotInfo info = ReadSlotInfo(path);
    std::vector<uint8_t> state;
    if (!ReadSlotState(path, state, error)) {
        return false;
    }
    info.name = name;
    return WriteSlot(path, std::move(state), info, error);
}

} // namespace emugbds::frontend
