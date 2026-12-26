#include "emugbds/frontend/LogFile.h"

#include "emugbds/frontend/Text.h"

#include <iostream>
#include <system_error>

namespace emugbds::frontend {

LogFile::LogFile(const std::filesystem::path& path) : console_(std::cerr.rdbuf()) {
    std::error_code error;
    if (std::filesystem::file_size(path, error) > kMaxSize && !error) {
        std::filesystem::path old = path;
        old += ".old";
        std::filesystem::rename(path, old, error); // fails while another window writes it: then it just goes on
    }
    file_.open(path, std::ios::app);
    std::cerr.rdbuf(this);
}


LogFile::~LogFile() {
    std::cerr.rdbuf(console_);
}


LogFile::int_type LogFile::overflow(int_type c) {
    if (traits_type::eq_int_type(c, traits_type::eof())) {
        return traits_type::not_eof(c);
    }
    console_->sputc(traits_type::to_char_type(c));
    if (traits_type::to_char_type(c) != '\n') {
        line_ += traits_type::to_char_type(c);
        return c;
    }
    if (written_ < kMaxSize) {
        line_ = LocalTime(static_cast<int64_t>(std::time(nullptr)), "%Y-%m-%d %H:%M:%S  ") + line_ + "\n";
        written_ += line_.size();
        file_ << line_ << std::flush; // the last line before a crash is the one that matters
    }
    line_.clear();
    return c;
}


int LogFile::sync() { return console_->pubsync(); }

} // namespace emugbds::frontend
