#pragma once

// How evenly frames come out, for the debug panel and --frame-stats. A histogram, so an hour costs no
// more memory than a second.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace emugbds::frontend {

// Where a frame's time went, in milliseconds. What is missing up to the whole frame is sleep.
struct FrameParts {
    double ui = 0.0;      // events and laying out the interface
    double emulate = 0.0; // the console, and queueing its sound
    double present = 0.0; // the picture's way to the graphics card
};

class FrameStats {
public:
    void Add(double milliseconds, const FrameParts& parts = {}) noexcept {
        if (milliseconds > worst_) {
            worst_parts_ = parts;
        }
        sum_.ui += parts.ui;
        sum_.emulate += parts.emulate;
        sum_.present += parts.present;
        ++buckets_[std::min(kBuckets - 1u, static_cast<size_t>(std::max(0.0, milliseconds) * kPerMillisecond))];
        ++frames_;
        total_ += milliseconds;
        worst_ = std::max(worst_, milliseconds);
    }

    uint64_t frames() const noexcept { return frames_; }
    double worst_ms() const noexcept { return worst_; }
    const FrameParts& worst_parts() const noexcept { return worst_parts_; } // of the longest frame
    FrameParts average_parts() const noexcept {
        const double count = static_cast<double>(std::max<uint64_t>(1u, frames_));
        return {sum_.ui / count, sum_.emulate / count, sum_.present / count};
    }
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
};

} // namespace emugbds::frontend
