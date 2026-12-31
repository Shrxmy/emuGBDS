#include "emugbds/frontend/InputScript.h"

#include "emugbds/core/ConsoleClock.h"
#include "emugbds/core/SaveFile.h"
#include "emugbds/frontend/SaveSlots.h"
#include "emugbds/input/GbaKeys.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <optional>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>

namespace emugbds::frontend {
namespace {

constexpr std::pair<std::string_view, input::GbaKey> kKeys[] = {
    {"a", input::GbaKey::A}, {"b", input::GbaKey::B}, {"x", input::GbaKey::X}, {"y", input::GbaKey::Y},
    {"l", input::GbaKey::L}, {"r", input::GbaKey::R}, {"start", input::GbaKey::Start}, {"select", input::GbaKey::Select},
    {"up", input::GbaKey::Up}, {"down", input::GbaKey::Down}, {"left", input::GbaKey::Left}, {"right", input::GbaKey::Right},
    {"mic", input::GbaKey::Microphone},
};
constexpr uint32_t kAllKeys = (1u << (static_cast<uint32_t>(input::GbaKey::Microphone) + 1u)) - 1u;
constexpr uint64_t kMaxFrame = 1'000'000'000u;           // half a year of play; keeps the sums below from overflowing
constexpr std::time_t kScriptTime = 1767268800;          // 2026-01-01 12:00
constexpr uint64_t kFramesPerSecond = 60u;               // for the clock chips only

template <typename T>
bool Number(std::string_view text, T& out) {
    const auto [end, result] = std::from_chars(text.data(), text.data() + text.size(), out);
    return result == std::errc{} && end == text.data() + text.size() && !text.empty();
}

// "N", "N-M", "N+COUNT", and with "/PERIOD" behind either of the last two.
bool Frames(std::string_view text, uint64_t& first, uint64_t& last, uint64_t& period) {
    period = 0;
    const size_t slash = text.find('/');
    const size_t mark = text.find_first_of("-+");
    if (slash != std::string_view::npos) {
        if (mark == std::string_view::npos || !Number(text.substr(slash + 1u), period) || period == 0u) {
            return false;
        }
        text = text.substr(0, slash);
    }
    if (!Number(text.substr(0, mark), first)) {
        return false;
    }
    last = first;
    if (mark != std::string_view::npos) {
        uint64_t end = 0;
        if (!Number(text.substr(mark + 1u), end) || end > kMaxFrame || first > kMaxFrame) {
            return false;
        }
        last = text[mark] == '-' ? end : first + end - 1u;
    }
    return first >= 1u && last >= first && last <= kMaxFrame;
}

// Names become files in the output folder, never anywhere else.
bool PlainName(const std::string& name) {
    return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

bool WritePictureImpl(const std::filesystem::path& path, const runtime::VideoFrame& frame, std::string& error) {
    const std::string header = "P6\n" + std::to_string(frame.width) + " " + std::to_string(frame.height) + "\n255\n";
    std::vector<uint8_t> bytes(header.begin(), header.end());
    const size_t pixels = static_cast<size_t>(frame.width) * frame.height;
    bytes.reserve(bytes.size() + pixels * 3u);
    for (size_t i = 0; i < pixels; ++i) {
        for (const uint32_t shift : {0u, 8u, 16u}) {
            bytes.push_back(static_cast<uint8_t>(frame.pixels[i] >> shift));
        }
    }
    return core::WriteFileReplacing(path, bytes, error);
}

} // namespace

bool WritePicture(const std::filesystem::path& path, const runtime::VideoFrame& frame, std::string& error) {
    return WritePictureImpl(path, frame, error);
}


bool InputScript::ParseLine(const std::string& line, std::string& error) {
    std::istringstream words(line.substr(0, line.find('#')));
    std::string when;
    std::string what;
    std::string extra;
    if (!(words >> when)) {
        return true;
    }
    uint64_t first = 0;
    uint64_t last = 0;
    uint64_t period = 0;
    if (!Frames(when, first, last, period)) {
        error = "\"" + when + "\" is not a frame or a range of frames";
        return false;
    }
    if (!(words >> what)) {
        error = "nothing to do on frame " + when;
        return false;
    }

    constexpr std::pair<std::string_view, Action> kActions[] = {
        {"reset", Action::Reset}, {"load", Action::Load}, {"shot", Action::Shot}, {"save", Action::Save}};
    const auto action = std::find_if(std::begin(kActions), std::end(kActions), [&](const auto& a) { return a.first == what; });
    if (action != std::end(kActions)) {
        Command command{first, action->second, {}};
        const bool named = command.action != Action::Reset;
        if (when.find_first_of("-+") != std::string::npos || (named && (!(words >> command.name) || !PlainName(command.name))) ||
            words >> extra) {
            error = what + " needs one frame" + (named ? " and a name of a-z, 0-9, - and _" : "");
            return false;
        }
        commands_.push_back(std::move(command));
    } else if (what == "loop") {
        std::string length;
        if (when.find_first_of("-+") != std::string::npos || loop_length_ != 0u || !(words >> length) ||
            !Number(length, loop_length_) || loop_length_ == 0u || loop_length_ > kMaxFrame || words >> extra) {
            error = "loop needs one frame and a length, once per script";
            return false;
        }
        loop_start_ = first; // does not make the script longer: --frames says how often it repeats
    } else {
        Hold hold{first, last, period};
        if (what == "touch") {
            hold.touch = true;
            std::string x;
            std::string y;
            if (!(words >> x >> y) || !Number(x, hold.x) || !Number(y, hold.y) || hold.x >= 256u || hold.y >= 192u || words >> extra) {
                error = "touch needs x (0-255) and y (0-191)";
                return false;
            }
        } else if (what == "sun") {
            std::string percent;
            if (!(words >> percent) || !Number(percent, hold.sunlight.emplace()) || *hold.sunlight > 100u || words >> extra) {
                error = "sun needs a percentage (0-100)";
                return false;
            }
        } else if (what == "tilt") {
            std::string x;
            std::string y;
            if (!(words >> x >> y) || !Number(x, hold.motion_x) || !Number(y, hold.motion_y) || hold.motion_x < -100 || hold.motion_x > 100 ||
                hold.motion_y < -100 || hold.motion_y > 100 || words >> extra) {
                error = "tilt needs x and y (-100 to 100)";
                return false;
            }
        } else {
            do {
                const auto key = std::find_if(std::begin(kKeys), std::end(kKeys), [&](const auto& k) { return k.first == what; });
                if (key == std::end(kKeys)) {
                    error = "unknown key or command \"" + what + "\"";
                    return false;
                }
                hold.keys |= input::GbaKeyMask(key->second);
            } while (words >> what);
        }
        holds_.push_back(hold);
    }
    last_frame_ = std::max(last_frame_, last);
    return true;
}


bool InputScript::Parse(std::istream& input, std::string& error) {
    *this = {};
    std::string line;
    for (int number = 1; std::getline(input, line); ++number) {
        if (!ParseLine(line, error)) {
            error = "line " + std::to_string(number) + ": " + error;
            return false;
        }
    }
    if (input.bad() || last_frame_ == 0u) {
        error = "the script is empty or cannot be read";
        return false;
    }
    std::stable_sort(commands_.begin(), commands_.end(), [](const Command& a, const Command& b) {
        return std::pair(a.frame, a.action) < std::pair(b.frame, b.action);
    });
    return true;
}


runtime::InputSnapshot InputScript::InputAt(uint64_t frame) const {
    if (loop_length_ != 0u && frame >= loop_start_) {
        frame = loop_start_ + (frame - loop_start_) % loop_length_;
    }
    runtime::InputSnapshot input;
    for (const Hold& hold : holds_) {
        if (frame < hold.first || frame > hold.last || (hold.period != 0u && (frame - hold.first) % hold.period >= kTapFrames)) {
            continue;
        }
        input.gba_press_mask |= hold.keys;
        input.sunlight = hold.sunlight.value_or(input.sunlight);
        if (hold.motion_x != 0 || hold.motion_y != 0) {
            input.motion_x = hold.motion_x;
            input.motion_y = hold.motion_y;
        }
        if (hold.touch) {
            input.touch_down = true;
            input.touch_x = hold.x;
            input.touch_y = hold.y;
        }
    }
    input.gba_release_mask = kAllKeys & ~input.gba_press_mask;
    return input;
}


bool RunScript(std::unique_ptr<Session>& session, const InputScript& script, uint64_t first, uint64_t last, const std::filesystem::path& folder,
               uint64_t& executed_frames, std::string& error, const std::filesystem::path& timings) {
    const uint64_t end = last != 0u ? last : script.last_frame();
    if (first == 0u || first > end || end > kMaxFrame) {
        error = "script frame range must start at 1 or later and end between the start and " + std::to_string(kMaxFrame);
        return false;
    }
    std::error_code folder_error; // now, not after an hour of play
    if (!folder.empty()) {
        std::filesystem::create_directories(folder, folder_error);
    }
    if (folder_error) {
        error = "cannot create the output folder " + folder.u8string() + ": " + folder_error.message();
        return false;
    }
    struct RestoreClock {
        std::time_t previous = core::fixed_console_time;
        ~RestoreClock() { core::fixed_console_time = previous; }
    } restore_clock;
    auto command = std::find_if(script.commands().begin(), script.commands().end(),
                                [&](const InputScript::Command& c) { return c.frame >= first; });
    runtime::TickResult result{};
    std::vector<double> frame_ms;
    if (!timings.empty()) frame_ms.reserve(static_cast<size_t>(end - first + 1));
    for (uint64_t frame = first; frame <= end; ++frame) {
        core::fixed_console_time = kScriptTime + static_cast<std::time_t>(frame / kFramesPerSecond);
        bool ran = false;
        const auto run = [&] {
            ran = true;
            const auto begin = std::chrono::steady_clock::now();
            if (!session->kernel().InjectInput(script.InputAt(frame), error) || !session->kernel().Tick(result, error)) {
                error = "frame " + std::to_string(frame) + ": " + error;
                return false;
            }
            ++executed_frames;
            if (!timings.empty()) frame_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
            return true;
        };
        for (; command != script.commands().end() && command->frame == frame; ++command) {
            const bool after = command->action == InputScript::Action::Shot || command->action == InputScript::Action::Save;
            if (after && !ran && !run()) {
                return false;
            }
            core::IEmuCore* core = session->kernel().active_core();
            const std::filesystem::path file = folder / command->name;
            std::vector<uint8_t> state;
            bool done = false;
            switch (command->action) {
            case InputScript::Action::Reset:
                if (core->FlushSave(error)) {
                    const runtime::BootConfig config = session->config();
                    session.reset(); // lets go of the save before it is claimed again
                    session = Session::Start(config, error);
                    done = session != nullptr;
                }
                if (session == nullptr) {
                    return false;
                }
                break;
            case InputScript::Action::Load:
                done = ReadSlotState(std::filesystem::path(file).concat(".state"), state, error) && core->LoadState(state, error);
                break;
            case InputScript::Action::Shot:
                error = "there is no picture"; // the frame a DS switches to its GBA mode has none
                done = result.output.video.has_value() &&
                    WritePicture(std::filesystem::path(file).concat(".ppm"), *result.output.video, error);
                break;
            case InputScript::Action::Save:
                done = core->SaveState(state, error) &&
                    core::WriteFileReplacing(std::filesystem::path(file).concat(".state"), state, error);
                break;
            }
            if (!done) {
                error = "frame " + std::to_string(frame) + ", " + command->name + ": " + error;
                return false;
            }
        }
        if (!ran && !run()) {
            return false;
        }
        if (result.status == runtime::TickStatus::Stopped) {
            error = "the console stopped on frame " + std::to_string(frame);
            return false;
        }
    }
    if (!timings.empty()) {
        std::ofstream out(timings);
        out << "{\"first_frame\":" << first << ",\"emulate_ms\":[";
        for (size_t i = 0; i < frame_ms.size(); ++i) out << (i ? "," : "") << frame_ms[i];
        out << "]}\n";
        if (!out) { error = "could not write frame timings"; return false; }
    }
    return true;
}

} // namespace emugbds::frontend
