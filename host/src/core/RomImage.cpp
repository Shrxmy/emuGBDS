#include "emugbds/core/RomImage.h"

#include "emugbds/core/SaveFile.h"

#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

namespace emugbds::core {
namespace {

#ifdef _WIN32
template <typename Answer>
bool QueryDrive(HANDLE drive, STORAGE_PROPERTY_ID property, Answer& answer) {
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = property;
    query.QueryType = PropertyStandardQuery;
    DWORD returned = 0u;
    return DeviceIoControl(drive, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &answer, sizeof(answer), &returned, nullptr) != 0;
}


// GetDriveType calls USB hard drives "fixed" too, so ask which bus the drive is on. Spinning disks are out
// as well: a seek in the middle of a frame is a stutter.
bool OnInternalSsd(const std::filesystem::path& path) {
    std::error_code error;
    const std::filesystem::path root = std::filesystem::canonical(path, error).root_path();
    if (error || GetDriveTypeW(root.c_str()) != DRIVE_FIXED) {
        return false;
    }
    const std::wstring device = L"\\\\.\\" + root.root_name().wstring();
    HANDLE drive = CreateFileW(device.c_str(), 0u, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0u, nullptr);
    if (drive == INVALID_HANDLE_VALUE) {
        return false;
    }
    STORAGE_DEVICE_DESCRIPTOR descriptor{};
    DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
    const bool known = QueryDrive(drive, StorageDeviceProperty, descriptor) && QueryDrive(drive, StorageDeviceSeekPenaltyProperty, seek);
    CloseHandle(drive);
    if (!known || descriptor.RemovableMedia || seek.IncursSeekPenalty) {
        return false;
    }
    return descriptor.BusType == BusTypeAta || descriptor.BusType == BusTypeSata || descriptor.BusType == BusTypeNvme ||
        descriptor.BusType == BusTypeRAID || descriptor.BusType == BusTypeSas;
}


// The file's bytes, or null to read it the ordinary way.
const uint8_t* MapFile(const std::filesystem::path& path, size_t& size) {
    // Cloud folders (OneDrive) may only have a stand-in on the disk, and fetching it can fail.
    constexpr DWORD kNotReallyHere = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & kNotReallyHere) != 0u || !OnInternalSsd(path)) {
        return nullptr;
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0u, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return nullptr;
    }
    const void* view = nullptr;
    LARGE_INTEGER length{};
    if (GetFileSizeEx(file, &length) && length.QuadPart >= static_cast<LONGLONG>(RomImage::kMapFrom) &&
        length.QuadPart <= static_cast<LONGLONG>(kMaxRomSize)) { // a larger one fails in ReadWholeFile
        if (HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0u, 0u, nullptr)) {
            view = MapViewOfFile(mapping, FILE_MAP_READ, 0u, 0u, 0u);
            CloseHandle(mapping); // the view keeps the mapping and the file open
        }
    }
    CloseHandle(file);
    // The last page reads as zeros past the end of the file, which is the padding up to a whole word.
    size = (static_cast<size_t>(length.QuadPart) + 3u) & ~size_t{3u};
    return static_cast<const uint8_t*>(view);
}
#endif

} // namespace

RomImage& RomImage::operator=(RomImage&& other) noexcept {
    if (this != &other) {
        Unmap();
        bytes_ = std::move(other.bytes_); // keeps its buffer, so data_ stays valid
        other.bytes_.clear();
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0u);
        mapped_ = std::exchange(other.mapped_, false);
        hash_ = std::exchange(other.hash_, std::nullopt);
    }
    return *this;
}


bool RomImage::Load(const std::filesystem::path& path, std::string& error) {
    RomImage loaded;
#ifdef _WIN32
    loaded.data_ = MapFile(path, loaded.size_);
    loaded.mapped_ = loaded.data_ != nullptr;
#endif
    if (!loaded.mapped_) {
        std::vector<uint8_t> bytes;
        if (!ReadWholeFile(path, bytes, error, 4u)) {
            loaded.size_ = 0u;
            return false;
        }
        loaded = RomImage(std::move(bytes));
    }
    *this = std::move(loaded);
    return true;
}


uint64_t RomImage::Hash() const noexcept {
    if (!hash_.has_value()) {
        uint64_t hash = 0xCBF29CE484222325u;
        for (size_t i = 0u; i < size_; ++i) {
            hash = (hash ^ data_[i]) * 0x100000001B3u;
        }
        hash_ = hash;
        ReleasePages();
    }
    return *hash_;
}


void RomImage::ReleasePages() const noexcept {
#ifdef _WIN32
    if (mapped_) {
        // Unlocking pages that were never locked fails, and takes them out of the working set (documented).
        VirtualUnlock(const_cast<uint8_t*>(data_), size_);
    }
#endif
}


void RomImage::Unmap() noexcept {
#ifdef _WIN32
    if (mapped_) {
        UnmapViewOfFile(data_);
    }
#endif
    mapped_ = false;
}

} // namespace emugbds::core
