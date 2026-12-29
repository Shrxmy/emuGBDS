#include "emugbds/inds/VideoMemory.h"
#include "emugbds/core/StateStream.h"

#include <algorithm>
#include <cstring>

namespace emugbds::inds {
namespace {

enum Bank : uint32_t { A, B, C, D, E, F, G, H, I };

constexpr std::array<uint32_t, 9> kBankSize = {
    0x20000u, 0x20000u, 0x20000u, 0x20000u, 0x10000u, 0x4000u, 0x4000u, 0x8000u, 0x4000u};
// LCDC (MST 0) addresses relative to 6800000h.
constexpr std::array<uint32_t, 9> kLcdcOffset = {
    0x00000u, 0x20000u, 0x40000u, 0x60000u, 0x80000u, 0x90000u, 0x94000u, 0x98000u, 0xA0000u};
// MST bits each bank decodes (A, B, H, I ignore bit 2).
constexpr std::array<uint8_t, 9> kMstMask = {3u, 3u, 7u, 7u, 7u, 7u, 7u, 3u, 3u};
// Pages per area; CPU addresses mirror within it.
constexpr std::array<uint32_t, 8> kAreaPages = {41u, 32u, 16u, 8u, 8u, 16u, 32u, 6u};
constexpr uint32_t kExtSlotSize = 0x2000u;

} // namespace

VideoMemory::VideoMemory() : palette_(0x800u, 0u), oam_(0x800u, 0u) {
    for (uint32_t bank = 0u; bank < banks_.size(); ++bank) {
        banks_[bank].assign(kBankSize[bank], 0u);
    }
    Reset();
}


void VideoMemory::Reset() {
    overlaps_.clear();
    for (auto& bank : banks_) {
        std::fill(bank.begin(), bank.end(), 0u);
    }
    std::fill(palette_.begin(), palette_.end(), 0u);
    std::fill(oam_.begin(), oam_.end(), 0u);
    control_ = {};
    Remap();
}


void VideoMemory::SetBankControl(uint32_t bank, uint8_t value) {
    if (bank < control_.size() && control_[bank] != value) {
        control_[bank] = value;
        Remap();
    }
}


uint8_t VideoMemory::vramstat() const noexcept {
    const auto arm7 = [&](uint32_t bank) { return (control_[bank] & 0x87u) == 0x82u; };
    return static_cast<uint8_t>((arm7(C) ? 1u : 0u) | (arm7(D) ? 2u : 0u));
}


void VideoMemory::MapPages(Area area, uint32_t first_page, uint32_t bank) {
    auto& pages = pages_[static_cast<size_t>(area)];
    const uint32_t count = kBankSize[bank] / kPageSize;
    for (uint32_t page = 0u; page < count && first_page + page < kAreaPages[static_cast<size_t>(area)]; ++page) {
        Map(pages[first_page + page], &banks_[bank][page * kPageSize], kPageSize);
    }
}


void VideoMemory::Map(uint8_t*& slot, uint8_t* data, uint32_t size) {
    if (slot == nullptr) {
        slot = data;
        return;
    }
    auto overlap = std::find_if(overlaps_.begin(), overlaps_.end(), [&](const Overlap& o) { return o.view.data() == slot; });
    if (overlap == overlaps_.end()) {
        overlaps_.push_back({{slot}, std::vector<uint8_t>(slot, slot + size), {}});
        overlap = overlaps_.end() - 1;
        slot = overlap->view.data();
    }
    overlap->banks.push_back(data);
    for (uint32_t i = 0u; i < size; ++i) {
        overlap->view[i] = static_cast<uint8_t>(overlap->view[i] | data[i]);
    }
    overlap->mapped = overlap->view;
}


void VideoMemory::FlushOverlaps() noexcept {
    for (Overlap& overlap : overlaps_) {
        for (size_t i = 0u; i < overlap.view.size(); ++i) {
            if (overlap.view[i] != overlap.mapped[i]) {
                for (uint8_t* bank : overlap.banks) {
                    bank[i] = overlap.view[i];
                }
            }
        }
        overlap.mapped = overlap.view;
    }
}


void VideoMemory::Remap() {
    FlushOverlaps();
    overlaps_.clear();
    for (auto& area : pages_) {
        area.fill(nullptr);
    }
    for (auto& engine : bg_ext_) {
        engine.fill(nullptr);
    }
    obj_ext_.fill(nullptr);

    for (uint32_t bank = 0u; bank < banks_.size(); ++bank) {
        const uint8_t control = control_[bank];
        if ((control & 0x80u) == 0u) {
            continue;
        }
        const uint32_t mst = control & kMstMask[bank];
        const uint32_t ofs = (control >> 3u) & 3u;
        const uint32_t small_ofs = (ofs & 1u) + (ofs >> 1u) * 4u; // F/G: 4000h*OFS.0 + 10000h*OFS.1, in pages
        uint8_t* data = banks_[bank].data();
        switch (mst) {
        case 0u:
            MapPages(Area::Lcdc, kLcdcOffset[bank] / kPageSize, bank);
            break;
        case 1u:
            if (bank <= D) {
                MapPages(Area::EngineABg, ofs * 8u, bank);
            } else if (bank == E) {
                MapPages(Area::EngineABg, 0u, bank);
            } else if (bank == F || bank == G) {
                MapPages(Area::EngineABg, small_ofs, bank);
            } else if (bank == H) {
                MapPages(Area::EngineBBg, 0u, bank);
            } else {
                MapPages(Area::EngineBBg, 2u, bank); // I at 6208000h
            }
            break;
        case 2u:
            if (bank == A || bank == B) {
                MapPages(Area::EngineAObj, (ofs & 1u) * 8u, bank);
            } else if (bank == C || bank == D) {
                MapPages(Area::Arm7, (ofs & 1u) * 8u, bank);
            } else if (bank == E) {
                MapPages(Area::EngineAObj, 0u, bank);
            } else if (bank == F || bank == G) {
                MapPages(Area::EngineAObj, small_ofs, bank);
            } else if (bank == H) {
                for (uint32_t slot = 0u; slot < 4u; ++slot) {
                    Map(bg_ext_[1][slot], data + slot * kExtSlotSize, kExtSlotSize);
                }
            } else {
                MapPages(Area::EngineBObj, 0u, bank); // I
            }
            break;
        case 3u:
            if (bank <= D) {
                MapPages(Area::Texture, ofs * 8u, bank); // texture image slot OFS
            } else if (bank == E) {
                MapPages(Area::TexturePalette, 0u, bank); // palette slots 0-3
            } else if (bank == F || bank == G) {
                MapPages(Area::TexturePalette, small_ofs, bank); // palette slot OFS.0 + OFS.1 * 4
            } else if (bank == I) {
                Map(obj_ext_[1], data, kExtSlotSize);
            }
            break;
        case 4u:
            if (bank == C) {
                MapPages(Area::EngineBBg, 0u, bank);
            } else if (bank == D) {
                MapPages(Area::EngineBObj, 0u, bank);
            } else if (bank == E) {
                for (uint32_t slot = 0u; slot < 4u; ++slot) {
                    Map(bg_ext_[0][slot], data + slot * kExtSlotSize, kExtSlotSize);
                }
            } else if (bank == F || bank == G) {
                const uint32_t first = (ofs & 1u) * 2u;
                Map(bg_ext_[0][first], data, kExtSlotSize);
                Map(bg_ext_[0][first + 1u], data + kExtSlotSize, kExtSlotSize);
            }
            break;
        case 5u:
            if (bank == F || bank == G) {
                Map(obj_ext_[0], data, kExtSlotSize);
            }
            break;
        default:
            break;
        }
    }
}


uint8_t* VideoMemory::CpuPointer(bool arm9, uint32_t address) noexcept {
    switch (address >> 24u) {
    case 0x05u:
        return arm9 ? &palette_[address & 0x7FFu] : nullptr;
    case 0x07u:
        return arm9 ? &oam_[address & 0x7FFu] : nullptr;
    case 0x06u:
        break;
    default:
        return nullptr;
    }
    Area area = Area::Arm7;
    uint32_t page = (address >> 14u) & 0xFu;
    if (arm9) {
        switch ((address >> 21u) & 7u) { // 2 MiB windows
        case 0u: area = Area::EngineABg; page = (address >> 14u) & 31u; break;
        case 1u: area = Area::EngineBBg; page = (address >> 14u) & 7u; break;
        case 2u: area = Area::EngineAObj; page = (address >> 14u) & 15u; break;
        case 3u: area = Area::EngineBObj; page = (address >> 14u) & 7u; break;
        default: area = Area::Lcdc; page = (address >> 14u) & 0x3Fu; break;
        }
        if (page >= kAreaPages[static_cast<size_t>(area)]) {
            return nullptr;
        }
    }
    uint8_t* base = pages_[static_cast<size_t>(area)][page];
    return base != nullptr ? base + (address & (kPageSize - 1u)) : nullptr;
}


uint8_t VideoMemory::Read8(Area area, uint32_t offset) const noexcept {
    const uint8_t* row = Row(area, offset);
    return row != nullptr ? *row : 0u;
}


bool VideoMemory::CopyArea(Area area, std::vector<uint8_t>& out) const {
    static constexpr std::array<uint8_t, kPageSize> kNothing{};
    const uint32_t pages = kAreaPages[static_cast<size_t>(area)];
    bool changed = false;
    out.resize(static_cast<size_t>(pages) * kPageSize);
    for (uint32_t page = 0u; page < pages; ++page) {
        const uint8_t* base = pages_[static_cast<size_t>(area)][page];
        uint8_t* target = out.data() + static_cast<size_t>(page) * kPageSize;
        const uint8_t* source = base != nullptr ? base : kNothing.data();
        if (std::memcmp(target, source, kPageSize) != 0) {
            std::memcpy(target, source, kPageSize);
            changed = true;
        }
    }
    return changed;
}


const uint8_t* VideoMemory::Row(Area area, uint32_t offset) const noexcept {
    const uint32_t pages = kAreaPages[static_cast<size_t>(area)];
    uint32_t page = offset / kPageSize;
    if (page >= pages) {
        page %= pages; // only mirrored offsets pay for the division
    }
    const uint8_t* base = pages_[static_cast<size_t>(area)][page];
    return base != nullptr ? base + (offset & (kPageSize - 1u)) : nullptr;
}


uint16_t VideoMemory::BgExtPalette(int engine, uint32_t slot, uint32_t index) const noexcept {
    const uint8_t* base = bg_ext_[engine][slot & 3u];
    const uint32_t offset = (index & 0xFFFu) * 2u;
    return base != nullptr ? static_cast<uint16_t>(base[offset] | (base[offset + 1u] << 8u)) : 0u;
}


uint16_t VideoMemory::ObjExtPalette(int engine, uint32_t index) const noexcept {
    const uint8_t* base = obj_ext_[engine];
    const uint32_t offset = (index & 0xFFFu) * 2u;
    return base != nullptr ? static_cast<uint16_t>(base[offset] | (base[offset + 1u] << 8u)) : 0u;
}


uint16_t VideoMemory::Palette(int engine, bool obj, uint32_t index) const noexcept {
    const uint32_t offset = static_cast<uint32_t>(engine) * 0x400u + (obj ? 0x200u : 0u) + (index & 0xFFu) * 2u;
    return static_cast<uint16_t>(palette_[offset] | (palette_[offset + 1u] << 8u));
}


uint16_t VideoMemory::LcdcBank16(uint32_t bank, uint32_t pixel) const noexcept {
    if (bank >= banks_.size() || (control_[bank] & (0x80u | kMstMask[bank])) != 0x80u) {
        return 0u; // Only a bank in LCDC mode can be displayed.
    }
    const auto& data = banks_[bank];
    const uint32_t offset = (pixel * 2u) % data.size();
    return static_cast<uint16_t>(data[offset] | (data[offset + 1u] << 8u));
}


void VideoMemory::WriteLcdcBank16(uint32_t bank, uint32_t pixel, uint16_t value) noexcept {
    if (bank >= banks_.size() || (control_[bank] & (0x80u | kMstMask[bank])) != 0x80u) {
        return;
    }
    auto& data = banks_[bank];
    const uint32_t offset = (pixel * 2u) % data.size();
    data[offset] = static_cast<uint8_t>(value);
    data[offset + 1u] = static_cast<uint8_t>(value >> 8u);
}


void VideoMemory::SyncState(core::StateStream& s) {
    s.Tag("VRAM");
    FlushOverlaps();
    for (std::vector<uint8_t>& bank : banks_) {
        s.Buffer(bank);
    }
    s.Value(control_);
    s.Buffer(palette_);
    s.Buffer(oam_);
    if (s.loading()) {
        overlaps_.clear(); // the banks are the loaded ones now
        Remap();
    }
}

} // namespace emugbds::inds
