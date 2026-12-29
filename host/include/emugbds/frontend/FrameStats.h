#pragma once

// How evenly frames come out, for the debug panel and --frame-stats. A histogram, so an hour costs no
// more memory than a second.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace emugbds::frontend {

// Where a frame's time went, in milliseconds. What is missing up to the whole frame is sleep.
struct FrameParts {
    double ui = 0.0;      // events and laying out the interface
    double emulate = 0.0; // the console, and queueing its sound
    double present = 0.0; // the picture's way to the graphics card
    // Parts of the above, to tell work from waiting:
    double events = 0.0;  // of ui: asking Windows what happened
    double swap = 0.0;    // of present: handing the finished window over
    double on_cpu = 0.0;  // of all three: what the thread really computed (0 where that cannot be measured)

    FrameParts& operator+=(const FrameParts& other) noexcept {
        ui += other.ui;
        emulate += other.emulate;
        present += other.present;
        events += other.events;
        swap += other.swap;
        on_cpu += other.on_cpu;
        return *this;
    }
    FrameParts Per(uint64_t frames) const noexcept {
        const double count = static_cast<double>(std::max<uint64_t>(1u, frames));
        return {ui / count, emulate / count, present / count, events / count, swap / count, on_cpu / count};
    }
};

class FrameStats {
public:
    struct SlowFrame {
        double milliseconds = 0.0;
        double at_seconds = 0.0; // of play, when it ended
        double clock = 0.0;      // the same on the PC's own clock, to compare with what another program measured
        FrameParts parts;
    };
    struct Second { // or a little more: whole frames
        double begin = 0.0; // on the PC's clock
        double end = 0.0;
        uint64_t frames = 0u;
        double worst_ms = 0.0;
        FrameParts sum;
        uint64_t underruns_total = 0u; // cumulative at the last frame, including gaps before the first sample
    };

    void KeepSeconds(bool keep) noexcept { keep_seconds_ = keep; } // about 100 bytes each
    const std::vector<Second>& seconds() const noexcept { return seconds_; }

    // `clock`: when the frame ended, in seconds.
    void Add(double milliseconds, const FrameParts& parts = {}, double clock = 0.0, uint64_t underruns = 0u) {
        if (keep_seconds_) {
            const double begin = clock - milliseconds / 1000.0;
            if (seconds_.empty() || seconds_.back().end - seconds_.back().begin >= 1.0 || begin - seconds_.back().end > 0.001) {
                seconds_.push_back({begin, begin, 0u, 0.0, {}}); // the last one is full, or there was a pause
            }
            Second& second = seconds_.back();
            second.end = clock;
            second.underruns_total = underruns;
            ++second.frames;
            second.worst_ms = std::max(second.worst_ms, milliseconds);
            second.sum += parts;
        }
        if (milliseconds > worst_) {
            worst_parts_ = parts;
        }
        sum_ += parts;
        ++buckets_[std::min(kBuckets - 1u, static_cast<size_t>(std::max(0.0, milliseconds) * kPerMillisecond))];
        ++frames_;
        total_ += milliseconds;
        worst_ = std::max(worst_, milliseconds);
        if (milliseconds > slowest_.back().milliseconds) {
            size_t place = slowest_.size() - 1u;
            for (; place > 0u && milliseconds > slowest_[place - 1u].milliseconds; --place) {
                slowest_[place] = slowest_[place - 1u];
            }
            slowest_[place] = {milliseconds, total_ / 1000.0, clock, parts};
        }
    }

    // How long the window showed an old picture before this one: a game can keep its speed while nobody sees it.
    void AddPicture(double milliseconds) noexcept {
        longest_gap_ = std::max(longest_gap_, milliseconds);
        long_gaps_ += milliseconds > kLongGap ? 1u : 0u;
    }
    static constexpr double kLongGap = 50.0; // three frames
    double longest_gap_ms() const noexcept { return longest_gap_; }
    uint64_t long_gaps() const noexcept { return long_gaps_; }

    uint64_t frames() const noexcept { return frames_; }
    double worst_ms() const noexcept { return worst_; }
    const FrameParts& worst_parts() const noexcept { return worst_parts_; } // of the longest frame
    const std::array<SlowFrame, 8>& slowest() const noexcept { return slowest_; } // the longest first; 0 ms: none
    FrameParts average_parts() const noexcept { return sum_.Per(frames_); }
    double average_fps() const noexcept { return total_ > 0.0 ? static_cast<double>(frames_) * 1000.0 / total_ : 0.0; }
    // The frame rate of the slowest `share` of the frames: 0.01 for the usual "1% low".
    double low_fps(double share) const noexcept {
        const uint64_t wanted = std::max<uint64_t>(1u, static_cast<uint64_t>(static_cast<double>(frames_) * share));
        uint64_t taken = 0u;
        double milliseconds = 0.0;
        for (size_t i = kBuckets; i-- > 0u && taken < wanted;) {
            const uint64_t count = std::min<uint64_t>(buckets_[i], wanted - taken);
            milliseconds += static_cast<double>(count) * (static_cast<double>(i) + 0.5) / kPerMillisecond;
            taken += count;
        }
        return milliseconds > 0.0 ? static_cast<double>(taken) * 1000.0 / milliseconds : 0.0;
    }

private:
    static constexpr size_t kBuckets = 4000u; // of 0.05 ms: up to 200 ms
    static constexpr double kPerMillisecond = 20.0;
    std::array<uint32_t, kBuckets> buckets_{};
    uint64_t frames_ = 0u;
    double total_ = 0.0;
    double worst_ = 0.0;
    FrameParts worst_parts_;
    FrameParts sum_;
    std::array<SlowFrame, 8> slowest_{};
    double longest_gap_ = 0.0;
    uint64_t long_gaps_ = 0u;
    bool keep_seconds_ = false;
    std::vector<Second> seconds_;
};

} // namespace emugbds::frontend
