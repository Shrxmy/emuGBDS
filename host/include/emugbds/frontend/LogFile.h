#pragma once

// Keeps a copy of everything written to std::cerr in a file next to the program, each line with its time.
// It stays on this PC. A file that has grown past kMaxSize becomes <name>.old, and one run writes at
// most that much, so it cannot fill a disk.

#include <filesystem>
#include <fstream>
#include <streambuf>
#include <string>

namespace emugbds::frontend {

class LogFile final : private std::streambuf {
public:
    static constexpr size_t kMaxSize = 256u * 1024u;

    explicit LogFile(const std::filesystem::path& path);
    ~LogFile() override;
    LogFile(const LogFile&) = delete;
    LogFile& operator=(const LogFile&) = delete;

private:
    int_type overflow(int_type c) override;
    int sync() override;

    std::ofstream file_;
    std::streambuf* console_;
    std::string line_;
    size_t written_ = 0u;
};

} // namespace emugbds::frontend
