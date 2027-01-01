#pragma once

// Lossless in-memory rewind ring buffer using XOR-delta + zero-run RLE compression.
// Stores one full reference state (head_) and compressed backward deltas so even multi-megabyte
// DS/DSi states fit tens of seconds of rewind in ~10-20 MiB of RAM.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

namespace emugbds::frontend {

class RewindBuffer {
public:
    static constexpr size_t kDefaultMaxBytes = 128u * 1024u * 1024u; // 128 MiB hard cap

    void Clear() {
        std::vector<uint8_t>().swap(head_); // gives the memory back, unlike clear()
        deltas_.clear();
        delta_bytes_ = 0u;
    }

    void Configure(size_t max_entries, size_t max_bytes = kDefaultMaxBytes) {
        max_entries_ = max_entries;
        max_bytes_ = max_bytes;
        Trim();
    }

    bool empty() const noexcept { return deltas_.empty(); }
    size_t count() const noexcept { return deltas_.size(); }
    size_t memory_bytes() const noexcept { return head_.capacity() + delta_bytes_; } // what is allocated, not only used

    void Push(std::vector<uint8_t> state) {
        if (max_entries_ == 0u || state.empty()) {
            return;
        }
        if (head_.empty() || head_.size() != state.size()) {
            head_ = std::move(state);
            deltas_.clear();
            delta_bytes_ = 0u;
            return;
        }
        std::vector<uint8_t> delta = EncodeXorRle(head_, state);
        delta_bytes_ += delta.capacity();
        deltas_.push_back(std::move(delta));
        head_ = std::move(state);
        Trim();
    }

    bool Pop(std::vector<uint8_t>& out_state) {
        if (deltas_.empty() || head_.empty()) {
            return false;
        }
        std::vector<uint8_t> delta = std::move(deltas_.back());
        deltas_.pop_back();
        delta_bytes_ -= delta.capacity();
        if (!ApplyXorRle(head_, delta)) {
            Clear();
            return false;
        }
        out_state = head_;
        return true;
    }

private:
    // Compact byte-oriented zero-run RLE of (a[i] ^ b[i]):
    //   0x00 <count:1..255>       -> <count> consecutive zero XOR bytes (unchanged)
    //   0x01 <len:1..255> <bytes> -> <len> literal XOR bytes (may include zeros)
    static std::vector<uint8_t> EncodeXorRle(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        const size_t n = a.size();
        std::vector<uint8_t> out;
        out.reserve(4096u);
        size_t i = 0u;
        while (i < n) {
            if ((a[i] ^ b[i]) == 0u) {
                // Most of a state does not change, and memcmp gets through that far faster than the loop.
                size_t run = n - i >= 255u && std::memcmp(a.data() + i, b.data() + i, 255u) == 0 ? 255u : 0u;
                while (i + run < n && run < 255u && (a[i + run] ^ b[i + run]) == 0u) {
                    ++run;
                }
                out.push_back(0x00u);
                out.push_back(static_cast<uint8_t>(run));
                i += run;
            } else {
                const size_t start = i;
                size_t len = 0u;
                while (i + len < n && len < 255u) {
                    // Break literal run if 3+ consecutive zeros start here.
                    if ((a[i + len] ^ b[i + len]) == 0u &&
                        i + len + 2u < n &&
                        (a[i + len + 1u] ^ b[i + len + 1u]) == 0u &&
                        (a[i + len + 2u] ^ b[i + len + 2u]) == 0u) {
                        break;
                    }
                    ++len;
                }
                out.push_back(0x01u);
                out.push_back(static_cast<uint8_t>(len));
                for (size_t k = 0u; k < len; ++k) {
                    out.push_back(static_cast<uint8_t>(a[start + k] ^ b[start + k]));
                }
                i += len;
            }
        }
        out.shrink_to_fit(); // kept for up to a minute, hundreds at a time
        return out;
    }

    static bool ApplyXorRle(std::vector<uint8_t>& state, const std::vector<uint8_t>& delta) {
        size_t pos = 0u;
        size_t di = 0u;
        const size_t n = state.size();
        while (di < delta.size()) {
            const uint8_t tag = delta[di++];
            if (di >= delta.size()) {
                return false;
            }
            const size_t len = delta[di++];
            if (pos + len > n) {
                return false;
            }
            if (tag == 0x00u) {
                pos += len;
            } else if (tag == 0x01u) {
                if (di + len > delta.size()) {
                    return false;
                }
                for (size_t k = 0u; k < len; ++k) {
                    state[pos + k] ^= delta[di + k];
                }
                di += len;
                pos += len;
            } else {
                return false;
            }
        }
        return pos == n;
    }

    void Trim() {
        while (!deltas_.empty() && (deltas_.size() > max_entries_ || memory_bytes() > max_bytes_)) {
            delta_bytes_ -= deltas_.front().capacity();
            deltas_.pop_front();
        }
        if (max_entries_ == 0u) {
            Clear();
        }
    }

    std::vector<uint8_t> head_;
    std::deque<std::vector<uint8_t>> deltas_;
    size_t delta_bytes_ = 0u; // their capacity
    size_t max_entries_ = 225u;
    size_t max_bytes_ = kDefaultMaxBytes;
};

} // namespace emugbds::frontend
