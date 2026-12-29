#include "emugbds/inds/Cp15.h"
#include "emugbds/core/StateStream.h"

#include <algorithm>

namespace emugbds::inds {
namespace {

constexpr uint32_t kMainId = 0x41059461u;      // ARMv5TE ARM946 rev 1
constexpr uint32_t kCacheType = 0x0F0D2112u;   // 8 KiB code, 4 KiB data, 32-byte lines
constexpr uint32_t kTcmSize = 0x00140180u;     // ITCM 32 KiB, DTCM 16 KiB
constexpr uint32_t kControlWritable = 0x000FF085u; // bits 0, 2, 7, 12-19
constexpr uint32_t kControlFixed = 0x00000078u;    // bits 3-6 always set

uint32_t Key(uint32_t crn, uint32_t crm, uint32_t opcode2) {
    return (crn << 8u) | (crm << 4u) | opcode2;
}

} // namespace

void Cp15::Reset() noexcept {
    control_ = kControlFixed | (1u << 13); // The DS boots with exception vectors at FFFF0000h.
    itcm_region_ = 0u;
    dtcm_region_ = 0u;
    ++map_revision_;
    halt_requested_ = false;
    stored_.clear();
    caches_ = {};
}


uint32_t Cp15::Stored(uint32_t crn, uint32_t crm, uint32_t opcode2) const noexcept {
    const auto it = stored_.find(Key(crn, crm, opcode2));
    return it != stored_.end() ? it->second : 0u;
}


void Cp15::RefreshCacheable() noexcept {
    // Both caches need the protection unit (control bit 0) to know what they may hold.
    const uint32_t enabled = (control_ & 1u) == 0u ? 0u :
        ((control_ & (1u << 2)) != 0u ? arm::CacheModel::kCacheData : 0u) | ((control_ & (1u << 12)) != 0u ? arm::CacheModel::kCacheCode : 0u);
    caches_.cacheable.fill(0u);
    caches_.bios_cacheable = false;
    if (enabled == 0u) {
        return;
    }
    const uint32_t data_regions = Stored(2u, 0u, 0u);
    const uint32_t code_regions = Stored(2u, 0u, 1u);
    for (uint32_t region = 0u; region < 8u; ++region) { // region 7 has the highest priority
        const uint32_t setting = Stored(6u, region, 0u);
        if ((setting & 1u) == 0u) {
            continue;
        }
        const uint64_t size = uint64_t{2u} << std::max((setting >> 1u) & 0x1Fu, 11u); // 4 KiB at least
        const uint64_t start = setting & 0xFFFFF000u & ~(size - 1u);
        const uint64_t end = start + size;
        const uint32_t flags = enabled & ((((data_regions >> region) & 1u) != 0u ? arm::CacheModel::kCacheData : 0u) |
            (((code_regions >> region) & 1u) != 0u ? arm::CacheModel::kCacheCode : 0u));
        const uint64_t first = std::max<uint64_t>(start, 0x02000000u);
        const uint64_t last = std::min<uint64_t>(end, 0x03000000u);
        for (uint64_t address = first; address < last; address += 0x1000u) {
            caches_.cacheable[(address >> 12u) & 0xFFFu] = static_cast<uint8_t>(flags);
        }
        if (start <= 0xFFFF0000u && end > 0xFFFF0000u) {
            caches_.bios_cacheable = (flags & arm::CacheModel::kCacheCode) != 0u;
        }
    }
}


// GBATEK "ARM CP15 Cache Control". Cleaning has nothing to do: memory is always up to date here.
void Cp15::CacheCommand(uint32_t crm, uint32_t opcode2, uint32_t value) noexcept {
    switch ((crm << 4u) | opcode2) {
    case 0x50u: caches_.code = {}; break;
    case 0x51u: caches_.code.Invalidate(value); break;
    case 0x60u: caches_.data = {}; break;
    case 0x61u:
    case 0xE1u: caches_.data.Invalidate(value); break;
    case 0xE2u: // by set and way
        caches_.data.lines[(value >> 5u) & 31u][value >> 30u] = 0u;
        caches_.data.last = 0u;
        break;
    case 0xD1u: caches_.code.Touch(value); break; // prefetch
    default: break;
    }
}


bool Cp15::Read(uint32_t opcode1, uint32_t crn, uint32_t crm, uint32_t opcode2, uint32_t& value) const {
    if (opcode1 != 0u) {
        return false;
    }
    if (crn == 0u && crm == 0u) {
        value = opcode2 == 1u ? kCacheType : opcode2 == 2u ? kTcmSize : kMainId; // 3..7 mirror the main ID.
        return true;
    }
    if (crn == 1u && crm == 0u && opcode2 == 0u) {
        value = control_;
        return true;
    }
    if (crn == 9u && crm == 1u) {
        value = opcode2 == 0u ? dtcm_region_ : (itcm_region_ & 0x3Eu);
        return true;
    }
    if (crn == 7u) {
        value = 0u; // Cache commands are write-only.
        return true;
    }
    value = Stored(crn, crm, crn == 6u ? 0u : opcode2);
    return true;
}


bool Cp15::Write(uint32_t opcode1, uint32_t crn, uint32_t crm, uint32_t opcode2, uint32_t value) {
    if (opcode1 != 0u) {
        return false;
    }
    if (crn == 0u) {
        return true; // ID registers are read-only.
    }
    if (crn == 1u && crm == 0u && opcode2 == 0u) {
        control_ = (value & kControlWritable) | kControlFixed;
        ++map_revision_;
        return true;
    }
    if (crn == 9u && crm == 1u) {
        (opcode2 == 0u ? dtcm_region_ : itcm_region_) = value & 0xFFFFF03Eu;
        ++map_revision_;
        return true;
    }
    if (crn == 7u) {
        if ((crm == 0u && opcode2 == 4u) || (crm == 8u && opcode2 == 2u)) {
            halt_requested_ = true; // Wait for interrupt.
        }
        CacheCommand(crm, opcode2, value);
        return true;
    }
    stored_[Key(crn, crm, crn == 6u ? 0u : opcode2)] = value; // PU regions are unified: C6,Cx,1 mirrors C6,Cx,0
    if (crn == 2u || crn == 6u) {
        ++map_revision_;
    }
    return true;
}


void Cp15::SyncState(core::StateStream& s) {
    s.Tag("CP15");
    s.Value(control_);
    s.Value(itcm_region_);
    s.Value(dtcm_region_);
    s.Value(halt_requested_);
    std::vector<std::array<uint32_t, 2>> stored;
    for (const auto& [key, value] : stored_) {
        stored.push_back({key, value});
    }
    s.Vector(stored);
    if (s.loading() && s.ok()) {
        stored_.clear();
        for (const auto& entry : stored) {
            stored_[entry[0]] = entry[1];
        }
        ++map_revision_; // the memory bus rebuilds its TCM windows
    }
    if (s.version() >= 7u) {
        s.Value(caches_.code);
        s.Value(caches_.data);
        const auto is_way = [](uint8_t way) { return way < 4u; };
        s.Require(std::all_of(caches_.code.victim.begin(), caches_.code.victim.end(), is_way) &&
            std::all_of(caches_.data.victim.begin(), caches_.data.victim.end(), is_way));
    } else {
        caches_ = {};
    }
}

} // namespace emugbds::inds
