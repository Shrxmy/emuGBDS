#pragma once
#include <array>
#include <cstdint>
#include <optional>

namespace emugbds::inds {
// GBATEK Nintendo numeric-title autoload block at 02000300h.
struct DsiAutoLoad {
    uint64_t old_title = 0;
    uint64_t new_title = 0;
    uint32_t flags = 0;
    static std::optional<DsiAutoLoad> Parse(const std::array<uint8_t, 0x20>& bytes);
};
} // namespace emugbds::inds
