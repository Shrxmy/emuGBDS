#pragma once

// Scripted runs: what is held and touched on which frame, and where to take pictures and states.
// docs/TESTING.md describes the file format. Frame 1 is the first frame that runs.

#include "emugbds/frontend/Session.h"

#include <cstdint>
#include <filesystem>
#include <istream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace emugbds::frontend {

class InputScript {
public:
    enum class Action { Reset, Load, Shot, Save }; // in the order they happen within one frame

    struct Command {
        uint64_t frame = 0;
        Action action = Action::Shot;
        std::string name; // a file name without folder or extension
    };

    // Replaces this script; on failure `error` names the line.
    bool Parse(std::istream& input, std::string& error);
    runtime::InputSnapshot InputAt(uint64_t frame) const;
    const std::vector<Command>& commands() const noexcept { return commands_; } // sorted
    uint64_t last_frame() const noexcept { return last_frame_; }

private:
    struct Hold {
        uint64_t first = 0;
        uint64_t last = 0;
        uint64_t period = 0; // 0 = held throughout, else for the first kTapFrames of every `period`
        uint32_t keys = 0;
        bool touch = false;
        uint32_t x = 0;
        uint32_t y = 0;
        std::optional<uint32_t> sunlight;
        int32_t motion_x = 0;
        int32_t motion_y = 0;
    };
    static constexpr uint64_t kTapFrames = 4; // long enough for games that read the keys every other frame

    bool ParseLine(const std::string& line, std::string& error);

    std::vector<Hold> holds_;
    std::vector<Command> commands_;
    uint64_t loop_start_ = 0;
    uint64_t loop_length_ = 0; // 0 = no loop
    uint64_t last_frame_ = 0;
};

bool WritePicture(const std::filesystem::path& path, const runtime::VideoFrame& frame, std::string& error);

// Runs frames `first` to `last` (0 = the script's last one); `first` is above 1 after loading a state of the frame before it. Pictures (.ppm) and states (.state) go to `folder`, which is made if it is not there.
// "reset" replaces the session, as Game > Restart does: the console starts again from its save file.
bool RunScript(std::unique_ptr<Session>& session, const InputScript& script, uint64_t first, uint64_t last, const std::filesystem::path& folder,
               uint64_t& executed_frames, std::string& error, const std::filesystem::path& timings = {});

} // namespace emugbds::frontend
