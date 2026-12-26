#pragma once

// Save-state serialization. Each component has one SyncState(StateStream&) that lists its
// fields; the same function saves (Writer) and loads (Reader), so the two cannot drift apart.
// Only plain values go through it: references, ROM/BIOS pointers, and lookup tables derived
// from other state are left alone and rebuilt by the owner after a load.

#include "emugbds/core/RomImage.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <exception>
#include <string>
#include <type_traits>
#include <vector>

namespace emugbds::core {

class StateStream {
public:
    static StateStream Writer() { return StateStream{}; }
    // Reads `data` up to `size` bytes (by default all of it).
    static StateStream Reader(const std::vector<uint8_t>& data, size_t size = SIZE_MAX) {
        StateStream stream;
        stream.loading_ = true;
        stream.input_ = &data;
        stream.limit_ = std::min(size, data.size());
        return stream;
    }

    bool loading() const noexcept { return loading_; }
    // The layout version of the file being loaded (the current one when saving).
    uint32_t version() const noexcept { return version_; }
    // False once a read ran past the end or a tag did not match; later reads leave values alone.
    bool ok() const noexcept { return ok_; }
    const std::string& error() const noexcept { return error_; }
    const std::vector<uint8_t>& data() const noexcept { return output_; }
    bool at_end() const noexcept { return !loading_ || position_ == limit_; }

    // A fixed-size value: integers, enums, bools, std::array or structs of those (no pointers).
    template <typename T>
    void Value(T& value) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>, "plain values only");
        Bytes(&value, sizeof(T));
    }

    // A bool goes through a byte, so a damaged file cannot produce an invalid bool.
    void Value(bool& value) {
        uint8_t byte = value ? 1u : 0u;
        Bytes(&byte, 1u);
        if (loading_ && ok_) {
            value = byte != 0u;
        }
    }

    // Passes over data an older version stored and this one no longer needs.
    void Skip(size_t size) {
        if (!ok_ || size > limit_ - position_) {
            Fail("state data is truncated");
            return;
        }
        position_ += size;
    }

    // A vector whose element count is stored too (its size may differ between states).
    template <typename T>
    void Vector(std::vector<T>& values) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>, "plain values only");
        uint64_t count = values.size();
        Value(count);
        if (loading_) {
            if (!ok_ || count > (limit_ - position_) / (sizeof(T) == 0u ? 1u : sizeof(T))) {
                Fail("state data is truncated");
                return;
            }
            values.resize(static_cast<size_t>(count));
        }
        if (!values.empty()) {
            Bytes(values.data(), values.size() * sizeof(T));
        }
    }

    // A fixed-size buffer (RAM, VRAM): its size must match, so a state cannot resize memory.
    template <typename T>
    void Buffer(std::vector<T>& values) {
        uint64_t count = values.size();
        Value(count);
        if (loading_ && ok_ && count != values.size()) {
            Fail("state memory size does not match");
            return;
        }
        if (!values.empty()) {
            Bytes(values.data(), values.size() * sizeof(T));
        }
    }

    template <typename T>
    void Deque(std::deque<T>& values) {
        std::vector<T> copy(values.begin(), values.end());
        Vector(copy);
        if (loading_ && ok_) {
            values.assign(copy.begin(), copy.end());
        }
    }

    // A four-letter section marker, so a mismatched layout fails where it starts.
    void Tag(const char (&tag)[5]) {
        std::array<char, 4> value{tag[0], tag[1], tag[2], tag[3]};
        const std::array<char, 4> expected = value;
        Value(value);
        if (loading_ && ok_ && value != expected) {
            Fail(std::string("state section ") + tag + " not found");
        }
    }

    // The game a state belongs to (size and FNV-1a hash of its ROM): a state from another game fails.
    void Identity(const RomImage& rom) {
        uint64_t size = rom.size();
        uint64_t hash = rom.Hash();
        const uint64_t expected_size = size;
        const uint64_t expected_hash = hash;
        Value(size);
        Value(hash);
        if (loading_ && ok_ && (size != expected_size || hash != expected_hash)) {
            Fail("the state is from a different game");
        }
    }

    // Loaded values that later code uses as indices or sizes must pass their range checks.
    void Require(bool valid) {
        if (loading_ && !valid) {
            Fail("the state has values out of range");
        }
    }

    void Fail(const std::string& message) {
        if (ok_) {
            ok_ = false;
            error_ = message;
        }
    }

    // Whole-machine save and load around a sync function (one that calls SyncState). The data ends
    // with a checksum, so a damaged file is refused before anything changes; a load that fails
    // later (a range check, memory) restores the machine from a snapshot taken first.
    template <typename Sync>
    static bool Save(Sync&& sync, std::vector<uint8_t>& out) {
        StateStream stream = Writer();
        stream.Header();
        sync(stream);
        uint64_t checksum = Checksum(stream.output_, stream.output_.size());
        stream.Value(checksum);
        out = std::move(stream.output_);
        return true;
    }
    template <typename Sync>
    static bool Load(Sync&& sync, const std::vector<uint8_t>& data, std::string& error) {
        uint64_t stored = 0u;
        const size_t payload = data.size() >= sizeof(stored) ? data.size() - sizeof(stored) : 0u;
        if (payload == 0u || (std::memcpy(&stored, data.data() + payload, sizeof(stored)), stored != Checksum(data, payload))) {
            error = "the state file is damaged";
            return false;
        }
        std::vector<uint8_t> snapshot;
        Save(sync, snapshot);
        StateStream stream = Reader(data, payload);
        stream.Header();
        try {
            sync(stream);
        } catch (const std::exception&) {
            stream.Fail("not enough memory to load the state");
        }
        if (stream.ok() && stream.at_end()) {
            return true;
        }
        error = stream.ok() ? "the state has unexpected extra data" : stream.error();
        StateStream undo = Reader(snapshot, snapshot.size() - sizeof(stored));
        undo.Header();
        try {
            sync(undo);
        } catch (const std::exception&) {
            error += "; the machine could not be restored (reset the game)";
        }
        return false;
    }

private:
    // Bump when any SyncState layout changes, and gate the change on version() so older files still load.
    static constexpr uint32_t kVersion = 7u;       // 0.5.0
    static constexpr uint32_t kOldestVersion = 6u; // 0.4.0

    void Header() {
        Tag("EGST");
        version_ = kVersion;
        Value(version_);
        if (loading_ && ok_ && (version_ < kOldestVersion || version_ > kVersion)) {
            Fail(version_ > kVersion ? "a newer emuGBDS made this state; update emuGBDS to load it"
                                     : "a version before 0.4.0 made this state; load it there and use the game's own save to go on here");
        }
    }

    StateStream() = default;

    static uint64_t Checksum(const std::vector<uint8_t>& data, size_t size) noexcept {
        uint64_t hash = 0xCBF29CE484222325u; // FNV-1a
        for (size_t i = 0u; i < size; ++i) {
            hash = (hash ^ data[i]) * 0x100000001B3u;
        }
        return hash;
    }

    void Bytes(void* data, size_t size) {
        if (!loading_) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            output_.insert(output_.end(), bytes, bytes + size);
            return;
        }
        if (!ok_ || size > limit_ - position_) {
            Fail("state data is truncated");
            return;
        }
        std::memcpy(data, input_->data() + position_, size);
        position_ += size;
    }

    bool loading_ = false;
    bool ok_ = true;
    uint32_t version_ = kVersion;
    std::string error_;
    std::vector<uint8_t> output_;
    const std::vector<uint8_t>* input_ = nullptr;
    size_t position_ = 0;
    size_t limit_ = 0;
};

} // namespace emugbds::core
