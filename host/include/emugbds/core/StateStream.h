#pragma once

// Save-state serialization. Each component has one SyncState(StateStream&) that lists its
// fields; the same function saves (Writer) and loads (Reader), so the two cannot drift apart.
// Only plain values go through it: references, ROM/BIOS pointers, and lookup tables derived
// from other state are left alone and rebuilt by the owner after a load. Nor may a struct have padding:
// what is in it is left over from other code, and equal machines would give different files.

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
        static_assert(std::has_unique_object_representations_v<T> || std::is_floating_point_v<T>, "padding would go into the file");
        Bytes(&value, sizeof(T));
    }

    // A moment on a machine's own clock, which reads `now`; ~0 is "never". The file has how far away it is, so equal machines
    // give equal files however long they have run, and a loaded one goes on with the clock it has.
    void Time(uint64_t& at, uint64_t now) {
        uint64_t left = at == ~uint64_t{0} ? at : at > now ? at - now : 0u;
        Value(left);
        Require(left == ~uint64_t{0} || left < (uint64_t{1} << 26u)); // two seconds: nothing takes longer
        if (loading_ && ok_) {
            at = left == ~uint64_t{0} ? left : now + left;
        }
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
        static_assert(std::has_unique_object_representations_v<T> || std::is_floating_point_v<T>, "padding would go into the file");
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
    // `saves_fit` is false for a machine that itself came from a state without the save chips' contents (see HasSaves).
    template <typename Sync>
    static bool Save(Sync&& sync, std::vector<uint8_t>& out, bool saves_fit = true) {
        StateStream stream = Writer();
        stream.saves_fit_ = saves_fit;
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

    // Whether a state has the save chips' contents that go with it. Those from before 0.6.0 left them out, and one made after
    // loading such a state has only the chips that happened to be there.
    static bool HasSaves(const std::vector<uint8_t>& data) noexcept {
        uint32_t version = 0u;
        if (data.size() >= 8u) {
            std::memcpy(&version, data.data() + 4u, sizeof(version)); // behind the "EGST" tag
        }
        return version >= kSavesVersion && (version & kSavesUnknown) == 0u;
    }
    static constexpr uint32_t kSavesVersion = 9u;
    static constexpr uint32_t kBiosVersion = 12u; // from here on a state says which BIOS files it needs
    static constexpr uint32_t kDsiWifiVersion = 16u;
    static constexpr uint32_t kDsiSdVersion = 18u;
    static constexpr uint32_t kSlot2AccessoryVersion = 19u;
    static constexpr uint32_t kSgbVersion = 20u;
    static constexpr uint32_t kSlot2GpioVersion = 21u; // and the infrared packets of a DS card
    static constexpr uint32_t kDsiArbitrationVersion = 17u;
    static constexpr uint32_t kDsiCameraVersion = 22u;
    static constexpr uint32_t kDsPeripheralsVersion = 23u;
    // Tells BIOS files apart; 0 stands for the built-in replacement.
    static uint64_t BiosId(const std::vector<uint8_t>& file) noexcept { return file.empty() ? 0u : Checksum(file, file.size()); }

private:
    // Bump when any SyncState layout changes, and gate the change on version() so older files still load.
    static constexpr uint32_t kVersion = kDsPeripheralsVersion;
    static constexpr uint32_t kOldestVersion = 6u; // 0.4.0
    static constexpr uint32_t kSavesUnknown = 1u << 31; // goes with the version number

    void Header() {
        Tag("EGST");
        version_ = saves_fit_ ? kVersion : kVersion | kSavesUnknown;
        Value(version_);
        version_ &= ~kSavesUnknown;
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
    bool saves_fit_ = true;
    uint32_t version_ = kVersion;
    std::string error_;
    std::vector<uint8_t> output_;
    const std::vector<uint8_t>* input_ = nullptr;
    size_t position_ = 0;
    size_t limit_ = 0;
};

} // namespace emugbds::core
