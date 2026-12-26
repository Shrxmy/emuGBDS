#pragma once

// Small text helpers the app's files share.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>

namespace emugbds::frontend {

inline std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

inline std::string FileName(const std::string& text) {
    return std::filesystem::u8path(text).filename().u8string();
}

// "screenshots/name.bmp": the folder next to the executable plus the file, short enough for the menu bar.
inline std::string ShortPath(const std::filesystem::path& path) {
    return (path.parent_path().filename() / path.filename()).u8string();
}

inline void CopyToBuffer(const std::string& text, char* buffer, size_t size) {
    std::snprintf(buffer, size, "%s", text.c_str());
}

inline std::string LocalTime(int64_t time, const char* format) {
    const std::time_t when = static_cast<std::time_t>(time);
    char text[64] = "";
    if (const std::tm* local = std::localtime(&when)) {
        std::strftime(text, sizeof(text), format, local);
    }
    return text;
}

} // namespace emugbds::frontend
