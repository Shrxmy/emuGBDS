#pragma once

// A cartridge ROM, read only. A big file on an internal SSD is mapped, so only the parts a game touches
// take memory and a 256 MiB card starts at once. Anything that can be unplugged or drop off the network
// is read into memory instead: a mapped file that goes away would take the program with it.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace emugbds::core {

class RomImage {
public:
    // Windows refuses to overwrite a mapped file. Homebrew is rebuilt while the emulator has it open, and
    // is small, so only images from this size up are mapped.
    static constexpr size_t kMapFrom = 8u * 1024u * 1024u;

    RomImage() = default;
    explicit RomImage(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)), data_(bytes_.data()), size_(bytes_.size()) {}
    ~RomImage() { Unmap(); }
    RomImage(RomImage&& other) noexcept { *this = std::move(other); }
    RomImage& operator=(RomImage&& other) noexcept;

    // Sizes are rounded up to whole words, padded with zeros. On failure the old image stays.
    bool Load(const std::filesystem::path& path, std::string& error);

    const uint8_t* data() const noexcept { return data_; }
    size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0u; }
    const uint8_t& operator[](size_t offset) const noexcept { return data_[offset]; }
    bool mapped() const noexcept { return mapped_; }
    // 64-bit FNV-1a of the image, worked out the first time it is asked for.
    uint64_t Hash() const noexcept;
    // Call after reading a mapped image from end to end: gives the pages back until the game asks for them.
    void ReleasePages() const noexcept;

private:
    void Unmap() noexcept;

    std::vector<uint8_t> bytes_; // empty when mapped
    const uint8_t* data_ = nullptr;
    size_t size_ = 0u;
    bool mapped_ = false;
    mutable std::optional<uint64_t> hash_;
};

} // namespace emugbds::core
