#pragma once

// What the program costs the PC, for the performance monitor in the CPU / IO panel. Nothing here asks the system
// or keeps a file: the panel hands in a reading while it is open, and the last two minutes stay in memory.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace emugbds::frontend {

// The whole program, right now. What the system does not tell stays empty.
struct ProcessUsage {
    std::optional<double> cpu_seconds; // computed since the start, all threads added up
    int processors = 0;                // logical ones in this PC; 0: unknown
    std::optional<uint64_t> working_set;
    std::optional<uint64_t> peak_working_set;
    std::optional<uint64_t> private_bytes;
};

class UsageMonitor {
public:
    static constexpr double kInterval = 1.0; // seconds between two readings
    static constexpr double kGap = 3.0;      // longer than this and nobody was looking: start over
    static constexpr size_t kHistory = 120u;

    bool Due(double now) const noexcept { return !last_time_ || now - *last_time_ >= kInterval; }

    // `now`: any clock that only goes forward, in seconds.
    void Add(const ProcessUsage& usage, double now) {
        cpu_share_.reset();
        if (last_time_ && now - *last_time_ > kGap) {
            working_set_.clear();
            private_bytes_.clear();
        } else if (last_time_ && now > *last_time_ && usage.cpu_seconds && usage_.cpu_seconds && usage.processors > 0) {
            cpu_share_ = std::clamp((*usage.cpu_seconds - *usage_.cpu_seconds) / ((now - *last_time_) * usage.processors), 0.0, 1.0);
        }
        Keep(working_set_, usage.working_set);
        Keep(private_bytes_, usage.private_bytes);
        usage_ = usage;
        last_time_ = now;
    }

    const ProcessUsage& usage() const noexcept { return usage_; }
    // Since the reading before, of all logical processors together: 1 = every one of them busy with this program.
    std::optional<double> cpu_share() const noexcept { return cpu_share_; }
    // In MiB, the oldest first.
    const std::vector<float>& working_set() const noexcept { return working_set_; }
    const std::vector<float>& private_bytes() const noexcept { return private_bytes_; }

private:
    static void Keep(std::vector<float>& history, const std::optional<uint64_t>& bytes) {
        if (!bytes) {
            return;
        }
        if (history.size() == kHistory) {
            history.erase(history.begin());
        }
        history.push_back(static_cast<float>(static_cast<double>(*bytes) / (1024.0 * 1024.0)));
    }

    ProcessUsage usage_;
    std::optional<double> last_time_;
    std::optional<double> cpu_share_;
    std::vector<float> working_set_;
    std::vector<float> private_bytes_;
};

} // namespace emugbds::frontend
