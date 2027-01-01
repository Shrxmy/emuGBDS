#include "emugbds/core/SaveFile.h"

#include "emugbds/core/SaveVault.h"

#include <chrono>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace emugbds::core {

bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out_bytes, std::string& error,
                   size_t round_to, size_t largest) {
    std::error_code size_error;
    const uintmax_t size = std::filesystem::file_size(path, size_error);
    if (size_error) {
        error = "Failed to open file: " + path.u8string();
        return false;
    }
    if (size == 0u) {
        error = "File is empty: " + path.u8string();
        return false;
    }
    if (size > largest) {
        error = "File is too large (" + std::to_string(size) + " bytes, at most " + std::to_string(largest) + "): " + path.u8string();
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        error = "Failed to open file: " + path.u8string();
        return false;
    }
    std::vector<uint8_t> bytes((static_cast<size_t>(size) + round_to - 1u) / round_to * round_to, 0u);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        error = "Failed to read file: " + path.u8string();
        return false;
    }
    out_bytes = std::move(bytes); // the old contents are freed here, not kept alongside
    return true;
}


bool WriteFileReplacing(const std::filesystem::path& path, const std::vector<uint8_t>& bytes, std::string& error) {
    std::filesystem::path temporary = path;
#ifdef _WIN32
    temporary += "." + std::to_string(GetCurrentProcessId()); // two windows may write the settings at once
#else
    temporary += "." + std::to_string(::getpid());
#endif
    temporary += ".tmp";
    std::string why;
#ifdef _WIN32
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0u, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0u;
    bool saved = file != INVALID_HANDLE_VALUE;
    // The bytes must be on the disk before the rename is, or a power cut leaves a file full of zeros.
    saved = saved && WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) != 0 &&
        written == bytes.size() && FlushFileBuffers(file) != 0;
    if (!saved) {
        why = std::system_category().message(static_cast<int>(GetLastError()));
    }
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
#else
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    const bool saved = !output.fail();
#endif
    std::error_code rename_error;
    if (saved) {
        std::filesystem::rename(temporary, path, rename_error);
        why = rename_error ? rename_error.message() : std::string();
    }
    if (!saved || rename_error) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        while (!why.empty() && (why.back() == '\n' || why.back() == '\r' || why.back() == '.')) {
            why.pop_back(); // Windows' own messages end their line
        }
        error = "Could not write " + path.u8string() + (why.empty() ? "" : ": " + why);
        return false;
    }
    return true;
}


int64_t FileTime(const std::filesystem::path& path) {
    std::error_code error;
    const auto written = std::filesystem::last_write_time(path, error);
    if (error) {
        return 0;
    }
    // C++17 has no conversion between the file clock and the system clock; their "now" links them.
    const auto age = std::filesystem::file_time_type::clock::now() - written;
    const auto when = std::chrono::system_clock::now() - std::chrono::duration_cast<std::chrono::system_clock::duration>(age);
    return static_cast<int64_t>(std::chrono::system_clock::to_time_t(when));
}


bool BatteryFile::Flush(const std::vector<uint8_t>& bytes, std::string& error) {
    if (!dirty_ || path_.empty() || bytes.empty()) {
        return true;
    }
    if (!archive_attempted_) {
        archive_failed_ = !ArchivePreviousSave(path_);
        if (archive_failed_ && rewound_) {
            write_failed_ = true;
            error = "The save in " + path_.u8string() + " may be newer than the loaded state and could not be copied to " +
                VaultFolder(path_).u8string() + ", so it was left alone. Check free space and write access there";
            return false; // tried again with the next flush
        }
        archive_attempted_ = true;
        rewound_ = false;
    }
    write_failed_ = !WriteFileReplacing(path_, bytes, error);
    dirty_ = write_failed_;
    return !write_failed_;
}


namespace {

// One name for one file, however its path was spelled.
std::filesystem::path LockPath(const std::filesystem::path& save) {
    std::error_code error;
    std::filesystem::path path = std::filesystem::weakly_canonical(save, error);
    if (error) {
        path = save;
    }
    return path.replace_extension(".sav.lock");
}

} // namespace

bool SameSave(const std::filesystem::path& a, const std::filesystem::path& b) {
    const std::filesystem::path first = LockPath(a);
    const std::filesystem::path second = LockPath(b);
#ifdef _WIN32
    return CompareStringOrdinal(first.c_str(), -1, second.c_str(), -1, TRUE) == CSTR_EQUAL; // as file names are compared
#else
    return first == second;
#endif
}


bool SaveLocks::Claim(const std::filesystem::path& save, const SaveLocks& previous) {
    std::filesystem::path path = LockPath(save);
    if (locks_.count(path) != 0u) {
        return false; // this session's other cartridge has the same save file
    }
    if (const auto held = previous.locks_.find(path); held != previous.locks_.end()) {
        locks_.insert(*held);
        return true;
    }
    auto lock = std::make_shared<FileLock>();
    if (!lock->Acquire(path)) {
        return false;
    }
    locks_.emplace(std::move(path), std::move(lock));
    return true;
}


bool SaveLocks::Holds(const std::filesystem::path& save) const {
    return locks_.count(LockPath(save)) != 0u;
}


bool FileLock::Acquire(const std::filesystem::path& path) noexcept {
    Release();
#ifdef _WIN32
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0u, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return GetLastError() != ERROR_SHARING_VIOLATION; // e.g. a read-only folder: nobody else has it either
    }
    handle_ = file;
    return true;
#else
    for (int tries = 0; tries < 16; ++tries) {
        const int file = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
        if (file < 0) {
            return true; // e.g. a read-only folder, as above
        }
        if (::flock(file, LOCK_EX | LOCK_NB) != 0) {
            const bool taken = errno == EWOULDBLOCK;
            ::close(file);
            return !taken;
        }
        struct stat locked{};
        struct stat named{};
        if (::fstat(file, &locked) == 0 && ::stat(path.c_str(), &named) == 0 &&
            locked.st_dev == named.st_dev && locked.st_ino == named.st_ino) {
            file_ = file;
            path_ = path;
            return true;
        }
        ::close(file); // the last holder deleted it between our open and our lock: take the new one
    }
    return false; // never sure it is ours, so the save is left alone
#endif
}


void FileLock::Release() noexcept {
#ifdef _WIN32
    if (handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
#else
    if (file_ >= 0) {
        ::unlink(path_.c_str()); // while it is still locked, so it can only be our own
        ::close(file_);
        file_ = -1;
    }
#endif
}


} // namespace emugbds::core
