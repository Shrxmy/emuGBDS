#pragma once

// What Download.cpp and Install.cpp share: the updater's folder, and running another program.

#include "emugbds/core/SaveFile.h"

#include <atomic>
#include <filesystem>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace emugbds::update::files {

inline std::filesystem::path Folder(const std::filesystem::path& install) { return install / "emugbds-update"; }
// A symbolic link or junction: what is written there would land somewhere else.
bool IsLink(const std::filesystem::path& path);
// Empties the updater's folder, all but the locks and the journal. A helper that has not quite ended keeps its files.
void Clean(const std::filesystem::path& install);
bool Lock(core::FileLock& lock, const std::filesystem::path& path, int seconds, const std::atomic<bool>* cancel = nullptr);

#ifdef _WIN32
class Process {
public:
    // `arguments` are ASCII. An empty `directory` means the current one. With `output`, what it prints is kept for Output().
    Process(const std::filesystem::path& program, const std::string& arguments, const std::filesystem::path& directory, DWORD flags, bool output = false);
    ~Process();
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    explicit operator bool() const noexcept { return process_ != nullptr; }
    bool Ended(DWORD milliseconds) const { return WaitForSingleObject(process_, milliseconds) == WAIT_OBJECT_0; }
    DWORD ExitCode() const;
    void Kill() const;
    std::string Output() const; // the first few KB, once it has ended

private:
    HANDLE process_ = nullptr;
    HANDLE read_ = nullptr;
};
#endif

} // namespace emugbds::update::files
