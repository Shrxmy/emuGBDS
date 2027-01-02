#include "emugbds/inds/MemoryBus.h"
#include "emugbds/core/StateStream.h"
#include "emugbds/inds/DefaultFirmware.h"
#include "emugbds/inds/HleBios.h"
#include "emugbds/nds/NdsCartridgeHeader.h"

#include "emugbds/core/SaveFile.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

namespace emugbds::inds {
namespace {

constexpr uint32_t kIoRegion = 0x04u;
constexpr std::array<uint8_t, 12> kDldiMagic = {0xED, 0xA5, 0x8D, 0xBF, ' ', 'C', 'h', 'i', 's', 'h', 'm', 0};
constexpr uint32_t kDldiSwi = 0xEFD1D1F0u;
constexpr uint32_t kBxLr = 0xE12FFF1Eu;

uint32_t ReadLe32(const uint8_t* bytes) noexcept {
    return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8u) | (uint32_t{bytes[2]} << 16u) | (uint32_t{bytes[3]} << 24u);
}

// GBATEK "DS Cart DLDI Driver". Replace the interface and code in a sparse ROM
// overlay that both the BIOS cartridge path and direct boot see.
std::vector<GameCard::DldiPatch> BuildDldiPatches(const core::RomImage& rom, const nds::NdsCartridgeHeaderInfo& header) {
    std::vector<GameCard::DldiPatch> patches;
    constexpr size_t first = 0x200u;
    if (rom.size() <= first) return patches;
    const uint8_t* end = rom.data() + rom.size();
    const uint8_t* cursor = rom.data() + first;
    constexpr size_t kMaxDldiStubs = 16u;
    while (patches.size() < kMaxDldiStubs && (cursor = std::find(cursor, end, kDldiMagic.front())) != end) {
        GameCard::DldiPatch patch;
        if (static_cast<size_t>(end - cursor) < patch.bytes.size()) break;
        const uint8_t* stub = cursor++;
        const auto offset = static_cast<uint32_t>(stub - rom.data());
        if ((offset & 3u) || !std::equal(kDldiMagic.begin(), kDldiMagic.end(), stub) || stub[0x0C] != 1u) continue;
        const unsigned allocated_size = stub[0x0F];
        if (allocated_size < 8u || allocated_size > 15u) continue;
        const uint32_t reserved = 1u << allocated_size;
        if (static_cast<size_t>(end - stub) < reserved) continue;
        const uint64_t stub_end = uint64_t{offset} + reserved;
        if (offset < uint64_t{header.arm7_rom_offset} + header.arm7_size && stub_end > header.arm7_rom_offset) continue;
        const uint64_t arm9_end = uint64_t{header.arm9_rom_offset} + header.arm9_size;
        const bool in_arm9 = offset >= header.arm9_rom_offset && offset < arm9_end;
        uint32_t text = ReadLe32(stub + 0x40);
        if (!text) {
            const uint32_t startup = ReadLe32(stub + 0x68) & ~1u;
            if (startup >= 0x80u) text = startup - 0x80u;
        }
        if (in_arm9) {
            const uint64_t address = uint64_t{header.arm9_ram_address} + offset - header.arm9_rom_offset;
            if (stub_end > arm9_end) continue;
            // The declared address can differ from the initial load address
            // when ARM9 startup code copies the driver to its final location.
            if (!text && address < 0x04000000u) text = static_cast<uint32_t>(address);
        } else if ((ReadLe32(stub + 0x68) & ~1u) != uint64_t{text} + 0x80u) {
            continue;
        }
        if ((text & 3u) || text < 0x02000000u || text > 0x04000000u - reserved) continue;

        patch.offset = offset;
        auto& bytes = patch.bytes;
        const auto put = [&](size_t field, uint32_t value) {
            for (unsigned i = 0; i < 4; ++i) bytes[field + i] = static_cast<uint8_t>(value >> (8u * i));
        };
        std::copy(kDldiMagic.begin(), kDldiMagic.end(), bytes.begin());
        bytes[0x0C] = 1u;
        bytes[0x0D] = 8u; // The driver occupies less than 256 bytes.
        bytes[0x0F] = static_cast<uint8_t>(allocated_size);
        constexpr char name[] = "emuGBDS virtual SD";
        std::copy(std::begin(name), std::end(name), bytes.begin() + 0x10);
        put(0x40, text);
        // Empty glue, GOT and BSS. The stub code contains no absolute references.
        for (size_t field = 0x44; field < 0x60; field += 4) put(field, text + static_cast<uint32_t>(bytes.size()));
        put(0x60, 0x53424745u); // "EGBS"
        put(0x64, 0x23u); // FEATURE_SLOT_NDS | FEATURE_MEDIUM_CANREAD | FEATURE_MEDIUM_CANWRITE
        for (uint32_t operation = 0; operation < 6; ++operation) {
            const uint32_t entry = 0x80u + operation * 8u;
            put(0x68u + operation * 4u, text + entry);
            put(entry, kDldiSwi + operation);
            put(entry + 4u, kBxLr);
        }
        patches.push_back(patch);
        cursor = stub + reserved;
    }
    rom.ReleasePages();
    return patches;
}

// Byte-lane mask of an aligned access of `size` bytes within its 32-bit word.
uint32_t LaneMask(uint32_t address, uint32_t size) {
    const uint32_t lanes = size == 4u ? 0xFFFFFFFFu : ((1u << (size * 8u)) - 1u);
    return lanes << ((address & 3u) * 8u);
}

bool LoadWords(const std::filesystem::path& path, std::vector<uint8_t>& out_bytes, std::string& error, size_t largest) {
    // Word-multiple sizes keep aligned 32-bit reads inside mirrored images.
    return core::ReadWholeFile(path, out_bytes, error, 4u, largest);
}

} // namespace

MemoryBus::MemoryBus(ConsoleModel model)
    : model_(model),
      dsi_(model == ConsoleModel::Dsi ? std::make_unique<DsiMemory>() : nullptr),
      main_ram_(model == ConsoleModel::Dsi ? kDsiMainRamSize : kMainRamSize, 0u),
      shared_wram_(kSharedWramSize, 0u),
      arm7_wram_(kArm7WramSize, 0u),
      itcm_(Cp15::kItcmPhysicalSize, 0u),
      dtcm_(Cp15::kDtcmPhysicalSize, 0u),
      arm9_read_pages_(arm::FastMemory::kPageCount, nullptr),
      arm9_write_pages_(arm::FastMemory::kPageCount, nullptr),
      arm7_read_pages_(arm::FastMemory::kPageCount, nullptr),
      arm7_write_pages_(arm::FastMemory::kPageCount, nullptr) {
    arm9_fast_.read_pages = arm9_read_pages_.data();
    arm9_fast_.write_pages = arm9_write_pages_.data();
    arm7_fast_.read_pages = arm7_read_pages_.data();
    arm7_fast_.write_pages = arm7_write_pages_.data();
    cp15_.Reset();
    RefreshDirectRegions();
    RefreshCpuMaps();
    io_.card().AttachRom(&nds_rom_);
    io_.card().AttachKeyTable(&bios7_);
    io_.Reset();
}

bool MemoryBus::LoadBios7(const std::filesystem::path& bios_path, std::string& error) {
    const bool loaded = LoadWords(bios_path, bios7_, error, dsi_ ? kMaxDsiBiosSize : core::kMaxBiosSize);
    RefreshDirectRegions();
    RefreshCpuMaps();
    return loaded;
}

bool MemoryBus::LoadBios9(const std::filesystem::path& bios_path, std::string& error) {
    const bool loaded = LoadWords(bios_path, bios9_, error, dsi_ ? kMaxDsiBiosSize : core::kMaxBiosSize);
    RefreshDirectRegions();
    RefreshCpuMaps();
    return loaded;
}

bool MemoryBus::HasBlankDsiStage1() const noexcept {
    if (!dsi_ || bios7_.size() != 0x10000u || bios9_.size() != 0x10000u) return false;
    const auto missing = [](const std::vector<uint8_t>& bios) {
        uint32_t pc = 0;
        for (unsigned branch = 0; branch < 4 && pc < 0xFFFCu; ++branch) {
            const uint32_t op = uint32_t(bios[pc]) | (uint32_t(bios[pc + 1]) << 8) |
                (uint32_t(bios[pc + 2]) << 16) | (uint32_t(bios[pc + 3]) << 24);
            if ((op & 0xFF000000u) != 0xEA000000u) break;
            pc += 8u + static_cast<uint32_t>(static_cast<int32_t>(op << 8u) >> 6);
        }
        return pc == 0x8000u && std::all_of(bios.begin() + 0x8000u, bios.begin() + 0x8020u, [](uint8_t b) { return b == 0; });
    };
    return missing(bios7_) && missing(bios9_);
}

void MemoryBus::SetDsiRamMode(uint32_t mode) {
    if (!dsi_) {
        return;
    }
    // GBATEK: values 0/1 select 4 MiB, 2 selects 16 MiB. Retail has no
    // second 16 MiB chip; keep debugger mode safely aliased to our real RAM.
    main_ram_mask_ = mode >= 2u ? kDsiMainRamSize - 1u : kMainRamSize - 1u;
    RefreshDirectRegions();
    RefreshCpuMaps();
}

void MemoryBus::SetDsiWramEnabled(bool enabled) {
    if (dsi_ && dsi_->wram_enabled != enabled) {
        dsi_->wram_enabled = enabled;
        RefreshWramPages();
    }
}

uint32_t MemoryBus::ReadDsiMemoryControl(int cpu, uint32_t address) const {
    if (!dsi_) {
        return 0;
    }
    if (address == 0x04004000u) {
        return cpu == 0 ? dsi_->rom & 3u : dsi_->rom;
    }
    const uint32_t index = (address - 0x04004040u) / 4u;
    return index < 5 ? dsi_->slots[index] : index < 8 ? dsi_->windows[cpu][index - 5] : index == 8 ? dsi_->protect : 0;
}

void MemoryBus::WriteDsiMemoryControl(int cpu, uint32_t address, uint32_t value, uint32_t mask) {
    if (!dsi_) {
        return;
    }
    if (address == 0x04004000u) {
        if (cpu == 1) {
            dsi_->rom |= value & mask & 0x703u; // Both BIOS locks are set-only, controlled by ARM7.
            RefreshDirectRegions();
            RefreshCpuMaps();
        }
        return;
    }
    const uint32_t index = (address - 0x04004040u) / 4u;
    if (index < 5 && cpu == 0) {
        for (unsigned lane = 0; lane < 4; ++lane) {
            const unsigned protect_bit = index == 0 ? lane : 8u + (index - 1u) * 4u + lane;
            const uint32_t writable = (index == 0 ? 0x8Du : 0x9Fu) << (lane * 8u);
            if (!(dsi_->protect & (1u << protect_bit))) {
                const uint32_t allowed = mask & writable;
                dsi_->slots[index] = (dsi_->slots[index] & ~allowed) | (value & allowed);
            }
        }
    } else if (index >= 5 && index < 8) {
        const uint32_t allowed = mask & (index == 5 ? 0x1FF03FF0u : 0x1FF83FF8u);
        auto& window = dsi_->windows[cpu][index - 5];
        window = (window & ~allowed) | (value & allowed);
    } else if (index == 8 && cpu == 1) {
        const uint32_t allowed = mask & 0x00FFFF0Fu;
        dsi_->protect = (dsi_->protect & ~allowed) | (value & allowed);
    }
    RefreshWramPages();
}

bool MemoryBus::DsiWramPointer(int cpu, uint32_t address, uint8_t*& out) {
    if (!dsi_ || !dsi_->wram_enabled || address < 0x03000000u || address >= 0x03800000u) {
        return false;
    }
    // A wins over B, B over C. A selected window hides old WRAM even when
    // its selected slot is disabled or belongs to the other processor.
    for (unsigned bank = 0; bank < 3; ++bank) {
        const uint32_t window = dsi_->windows[cpu][bank];
        const unsigned shift = bank == 0 ? 16 : 15;
        const uint32_t start = 0x03000000u + ((window & (bank == 0 ? 0xFF0u : 0xFF8u)) << 12u);
        const uint32_t end = 0x03000000u + ((window >> (bank == 0 ? 20u : 19u)) & (bank == 0 ? 0x1FFu : 0x3FFu)) * (1u << shift);
        if (address < start || address >= end) {
            continue;
        }
        const unsigned size_code = (window >> 12u) & 3u;
        const unsigned slots = bank == 0 ? (1u << (size_code == 0 ? 0 : size_code - 1)) : 1u << size_code;
        const unsigned slot = (address >> shift) & (slots - 1u);
        const unsigned physical_count = bank == 0 ? 4 : 8;
        out = nullptr;
        for (unsigned physical = 0; physical < physical_count; ++physical) {
            const unsigned byte = bank == 0 ? physical : 4 + (bank - 1) * 8 + physical;
            const uint32_t control = (dsi_->slots[byte / 4] >> ((byte % 4) * 8u)) & 0xFFu;
            if ((control & 0x80u) && (control & (bank == 0 ? 1u : 3u)) == static_cast<unsigned>(cpu) &&
                ((control >> 2u) & (physical_count - 1u)) == slot) {
                out = dsi_->wram.data() + bank * 0x40000u + (physical << shift) + (address & ((1u << shift) - 1u));
                break;
            }
        }
        return true;
    }
    return false;
}

void MemoryBus::OverlayDsiWramPages(int cpu) {
    if (!dsi_) {
        return;
    }
    auto& reads = cpu == 0 ? arm9_read_pages_ : arm7_read_pages_;
    auto& writes = cpu == 0 ? arm9_write_pages_ : arm7_write_pages_;
    constexpr unsigned shift = arm::FastMemory::kPageShift;
    for (uint32_t page = 0x03000000u >> shift; page < (0x03800000u >> shift); ++page) {
        uint8_t* pointer = nullptr;
        if (DsiWramPointer(cpu, page << shift, pointer)) {
            reads[page] = writes[page] = pointer;
        }
    }
    for (uint32_t page = 0x0C000000u >> shift; page < (0x0E000000u >> shift); ++page) {
        reads[page] = writes[page] = main_ram_mask_ == kDsiMainRamSize - 1u ?
            main_ram_.data() + ((page << shift) & main_ram_mask_) : nullptr;
    }
}


void MemoryBus::RefreshDirectRegions() {
    direct_ = {};
    for (auto& cpu : direct_) {
        cpu[0x02u] = {main_ram_.data(), kMainRamBase, 0x01000000u, main_ram_mask_, true};
    }
    direct_[1][0x03u] = {arm7_wram_.data(), 0x03800000u, 0x00800000u, kArm7WramSize - 1u, true};
    const uint8_t* bios7_ptr = !HasBios7() ? HleBios::Arm7Image() : bios7_.data();
    const uint32_t bios7_size = !HasBios7() ? HleBios::kArm7ImageSize : static_cast<uint32_t>(bios7_.size());
    direct_[1][0x00u] = {const_cast<uint8_t*>(bios7_ptr), 0u, bios7_size, 0xFFFFFFFFu, false};
    const uint8_t* bios9_ptr = !HasBios9() ? HleBios::Arm9Image() : bios9_.data();
    const size_t bios9_size = !HasBios9() ? HleBios::kArm9ImageSize : bios9_.size();
    if (bios9_size != 0u && (bios9_size & (bios9_size - 1u)) == 0u) { // mirrors by masking
        direct_[0][0xFFu] = {const_cast<uint8_t*>(bios9_ptr), kArm9BiosBase, kArm9BiosRegionSize, static_cast<uint32_t>(bios9_size - 1u), false};
    }
    if (dsi_) {
        direct_[1][0].size = std::min(direct_[1][0].size, (dsi_->rom & 0x100u) ? 0x8000u : 0x10000u);
        if (direct_[0][0xFF].base) {
            direct_[0][0xFF].size = (dsi_->rom & 1u) ? 0x8000u : 0x10000u;
        }
        for (auto& cpu : direct_) {
            if (main_ram_mask_ == kDsiMainRamSize - 1u) {
                cpu[0x0C] = cpu[0x02];
                cpu[0x0C].start = 0x0C000000u;
                cpu[0x0D] = cpu[0x02];
                cpu[0x0D].start = 0x0D000000u;
            }
        }
    }
    RefreshArm7Pages();
}


void MemoryBus::RefreshArm9Pages() {
    constexpr uint32_t kShift = arm::FastMemory::kPageShift;
    constexpr uint32_t kSize = arm::FastMemory::kPageSize;
    constexpr uint32_t kMask = arm::FastMemory::kPageMask;
    constexpr uint32_t kCount = arm::FastMemory::kPageCount;

    std::fill(arm9_read_pages_.begin(), arm9_read_pages_.end(), nullptr);
    std::fill(arm9_write_pages_.begin(), arm9_write_pages_.end(), nullptr);

    // Main RAM: 0x02000000..0x02FFFFFF (4 MiB mirrored across 16 MiB).
    for (uint32_t p = 0x02000000u >> kShift; p < (0x03000000u >> kShift); ++p) {
        uint8_t* ptr = main_ram_.data() + ((p << kShift) & main_ram_mask_);
        arm9_read_pages_[p] = ptr;
        arm9_write_pages_[p] = ptr;
    }

    // Shared WRAM: 0x03000000..0x03FFFFFF.
    if (wramcnt_ != 3u) {
        for (uint32_t p = 0x03000000u >> kShift; p < (0x04000000u >> kShift); ++p) {
            uint8_t* ptr = nullptr;
            if (wramcnt_ == 0u) {
                ptr = shared_wram_.data() + ((p & 1u) << kShift);
            } else if (wramcnt_ == 1u) {
                ptr = shared_wram_.data() + 0x4000u;
            } else {
                ptr = shared_wram_.data();
            }
            arm9_read_pages_[p] = ptr;
            arm9_write_pages_[p] = ptr;
        }
    }

    OverlayDsiWramPages(0);

    // DTCM overlays RAM/WRAM underneath; ITCM has priority over DTCM.
    if (cp15_.dtcm_enabled()) {
        const uint32_t base = cp15_.dtcm_base();
        const uint64_t size = cp15_.dtcm_size();
        const bool load_mode = cp15_.dtcm_load_mode();
        const bool wraps = static_cast<uint64_t>(base) + size > 0x100000000ull;
        if (!wraps && (base & kMask) == 0u && size >= kSize && (size & kMask) == 0u) {
            if (base < 0x10000000u) {
                const uint32_t start_p = base >> kShift;
                const uint32_t end_p = static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(base) + size, 0x10000000ull) >> kShift);
                for (uint32_t p = start_p; p < end_p; ++p) {
                    arm9_write_pages_[p] = dtcm_.data();
                    if (!load_mode) {
                        arm9_read_pages_[p] = dtcm_.data();
                    }
                }
            }
        } else if (wraps) {
            std::fill(arm9_read_pages_.begin(), arm9_read_pages_.end(), nullptr);
            std::fill(arm9_write_pages_.begin(), arm9_write_pages_.end(), nullptr);
        } else if (base < 0x10000000u && size > 0u) {
            const uint32_t start_p = base >> kShift;
            const uint32_t end_p = static_cast<uint32_t>(std::min<uint64_t>((static_cast<uint64_t>(base) + size + kMask) >> kShift, kCount));
            for (uint32_t p = start_p; p < end_p; ++p) {
                arm9_read_pages_[p] = nullptr;
                arm9_write_pages_[p] = nullptr;
            }
        }
    }

    if (cp15_.itcm_enabled()) {
        const uint64_t size = cp15_.itcm_size();
        const bool load_mode = cp15_.itcm_load_mode();
        if (size >= kSize) {
            const uint32_t end_p = static_cast<uint32_t>(std::min<uint64_t>(size, 0x10000000ull) >> kShift);
            for (uint32_t p = 0u; p < end_p; ++p) {
                uint8_t* ptr = itcm_.data() + ((p & 1u) << kShift);
                arm9_write_pages_[p] = ptr;
                if (!load_mode) {
                    arm9_read_pages_[p] = ptr;
                }
            }
        } else if (size > 0u) {
            arm9_read_pages_[0] = nullptr;
            arm9_write_pages_[0] = nullptr;
        }
    }
    const auto& bios = direct_[0][0xFF];
    arm9_fast_.high_bios = bios.base;
    arm9_fast_.high_bios_mask = bios.mask;
    arm9_fast_.high_bios_size = bios.size;
    // TCM takes priority over BIOS too. An unusual high TCM window uses the
    // ordinary decoder rather than caching a page with mixed backing stores.
    if (tcm_.itcm_read_end > kArm9BiosBase ||
        (tcm_.dtcm_read_size && uint64_t(tcm_.dtcm_base) < uint64_t(kArm9BiosBase) + bios.size &&
         uint64_t(tcm_.dtcm_base) + tcm_.dtcm_read_size > kArm9BiosBase)) {
        arm9_fast_.high_bios = nullptr;
    }
    ++arm9_fast_.revision;
}


void MemoryBus::RefreshArm7Pages() {
    constexpr uint32_t kShift = arm::FastMemory::kPageShift;
    constexpr uint32_t kSize = arm::FastMemory::kPageSize;

    std::fill(arm7_read_pages_.begin(), arm7_read_pages_.end(), nullptr);
    std::fill(arm7_write_pages_.begin(), arm7_write_pages_.end(), nullptr);

    // BIOS7: 0x00000000..size (read-only).
    const uint8_t* bios7_ptr = !HasBios7() ? HleBios::Arm7Image() : bios7_.data();
    const size_t bios7_size = !HasBios7() ? HleBios::kArm7ImageSize : bios7_.size();
    const size_t visible_bios7 = dsi_ && (dsi_->rom & 0x100u) ? std::min<size_t>(bios7_size, 0x8000u) : bios7_size;
    const uint32_t bios7_pages = static_cast<uint32_t>(std::min<size_t>(visible_bios7 / kSize, 0x01000000u >> kShift));
    for (uint32_t p = 0u; p < bios7_pages; ++p) {
        arm7_read_pages_[p] = bios7_ptr + (p << kShift);
    }

    // Main RAM: 0x02000000..0x02FFFFFF.
    for (uint32_t p = 0x02000000u >> kShift; p < (0x03000000u >> kShift); ++p) {
        uint8_t* ptr = main_ram_.data() + ((p << kShift) & main_ram_mask_);
        arm7_read_pages_[p] = ptr;
        arm7_write_pages_[p] = ptr;
    }

    // ARM7 WRAM upper half: 0x03800000..0x03FFFFFF (64 KiB mirrored).
    for (uint32_t p = 0x03800000u >> kShift; p < (0x04000000u >> kShift); ++p) {
        uint8_t* ptr = arm7_wram_.data() + ((p & 3u) << kShift);
        arm7_read_pages_[p] = ptr;
        arm7_write_pages_[p] = ptr;
    }

    // ARM7 WRAM lower half: 0x03000000..0x037FFFFF depends on WRAMCNT.
    for (uint32_t p = 0x03000000u >> kShift; p < (0x03800000u >> kShift); ++p) {
        uint8_t* ptr = nullptr;
        switch (wramcnt_) {
        case 0u: ptr = arm7_wram_.data() + ((p & 3u) << kShift); break;
        case 1u: ptr = shared_wram_.data(); break;
        case 2u: ptr = shared_wram_.data() + 0x4000u; break;
        default: ptr = shared_wram_.data() + ((p & 1u) << kShift); break;
        }
        arm7_read_pages_[p] = ptr;
        arm7_write_pages_[p] = ptr;
    }
    OverlayDsiWramPages(1);
    ++arm7_fast_.revision;
}


void MemoryBus::RefreshWramPages() {
    if (dsi_) {
        RefreshArm9Pages();
        RefreshArm7Pages();
        return;
    }
    RefreshArm9Pages();
    constexpr uint32_t kShift = arm::FastMemory::kPageShift;
    for (uint32_t p = 0x03000000u >> kShift; p < (0x03800000u >> kShift); ++p) {
        uint8_t* ptr = nullptr;
        switch (wramcnt_) {
        case 0u: ptr = arm7_wram_.data() + ((p & 3u) << kShift); break;
        case 1u: ptr = shared_wram_.data(); break;
        case 2u: ptr = shared_wram_.data() + 0x4000u; break;
        default: ptr = shared_wram_.data() + ((p & 1u) << kShift); break;
        }
        arm7_read_pages_[p] = ptr;
        arm7_write_pages_[p] = ptr;
    }
    ++arm7_fast_.revision;
}

bool MemoryBus::ConfigureDsiSd(bool enabled, const std::filesystem::path& path, std::string& error, bool write_back) {
    error.clear();
    if (!dsi_) { error = "SD card requires DSi mode"; return false; }
    if (!enabled) { dsi_->sd.Close(); return true; }
    if (path.empty()) { dsi_->sd.Create(); return true; }
    return dsi_->sd.Open(path, error, write_back);
}

void MemoryBus::ConfigureDldi(bool enabled, std::filesystem::path path, bool write_back) {
    dldi_enabled_ = !dsi_ && (enabled || !path.empty());
    dldi_image_ = std::move(path);
    dldi_write_back_ = write_back;
}

bool MemoryBus::FlushSd(std::string& error) {
    DsiSdCard* card = dsi_ ? &dsi_->sd : dldi_sd_.get();
    return !card || card->Flush(error);
}

bool MemoryBus::HandleDldiSwi(uint32_t pc, std::array<uint32_t, 16>& registers) {
    if (!dldi_sd_ || pc >= 0x04000000u) return false;
    const uint8_t* instruction = cp15_.itcm_enabled() && !cp15_.itcm_load_mode() && pc < cp15_.itcm_size()
        ? &itcm_[pc & (Cp15::kItcmPhysicalSize - 1u)] : Arm9Pointer(pc, false, false);
    if (!instruction) return false;
    const uint32_t operation = ReadLe32(instruction) - kDldiSwi;
    if (operation >= 6u) return false;

    const bool write = operation == 3u;
    if (operation != 2u && !write) {
        registers[0] = 1u; // startup, inserted, clear status and shutdown
        return true;
    }
    const uint32_t sector = registers[0], count = registers[1], buffer = registers[2];
    registers[0] = 0u;
    static constexpr uint32_t sector_size = static_cast<uint32_t>(DsiSdCard::Sector{}.size());
    const uint64_t bytes = uint64_t{count} * sector_size;
    if (sector > dldi_sd_->sector_count() || count > dldi_sd_->sector_count() - sector ||
        (count && (!buffer || uint64_t{buffer} + bytes > 0x04000000u))) return true;

    // RAM and TCM mappings are aligned to at least 512 bytes. Validate every
    // mapped chunk before touching the card or overwriting any guest memory.
    const auto chunk = [](uint32_t address) { return sector_size - (address & (sector_size - 1u)); };
    for (uint64_t offset = 0; offset < bytes;) {
        const uint32_t address = buffer + static_cast<uint32_t>(offset);
        if (!Arm9Pointer(address, !write, true)) return true;
        offset += chunk(address);
    }
    DsiSdCard::Sector data{};
    uint32_t address = buffer;
    for (uint32_t i = 0; i < count; ++i) {
        if (!write && !dldi_sd_->ReadSectors(sector + i, 1, data.data())) return true;
        for (uint32_t done = 0; done < sector_size;) {
            const uint32_t length = std::min(chunk(address), sector_size - done);
            uint8_t* ram = Arm9Pointer(address, !write, true);
            if (write) std::memcpy(data.data() + done, ram, length);
            else std::memcpy(ram, data.data() + done, length);
            done += length;
            address += length;
        }
        if (write && !dldi_sd_->WriteSectors(sector + i, 1, data.data())) return true;
    }
    registers[0] = 1u;
    return true;
}

bool MemoryBus::LoadDsiNand(const std::filesystem::path& path, std::string& error) {
    if (!dsi_) { error = "NAND requires DSi mode"; return false; }
    return dsi_->nand.Open(path, error);
}

bool MemoryBus::LoadFirmware(const std::filesystem::path& firmware_path, std::string& error) {
    std::vector<uint8_t> loaded;
    if (!LoadWords(firmware_path, loaded, error, core::kMaxFirmwareSize)) {
        return false;
    }
    std::filesystem::path save_path = firmware_path;
    save_path.replace_extension(".sav");
    std::error_code exists_error;
    if (std::filesystem::exists(save_path, exists_error)) {
        std::vector<uint8_t> saved;
        if (!LoadWords(save_path, saved, error, core::kMaxFirmwareSize)) {
            return false;
        }
        if (saved.size() != loaded.size()) {
            error = "Firmware save " + save_path.u8string() + " does not match the size of " + firmware_path.u8string();
            return false; // refusing beats silently dropping the user's settings
        }
        loaded = std::move(saved);
    }
    firmware_ = std::move(loaded);
    firmware_save_path_ = std::move(save_path);
    io_.rtc().clock().Load(std::filesystem::path(firmware_path).replace_extension(".rtc"));
    has_real_firmware_ = true;
    return true;
}

void MemoryBus::LoadDefaultFirmware() {
    firmware_ = BuildDefaultFirmware();
    firmware_save_path_.clear();
    io_.rtc().clock().Load({});
    has_real_firmware_ = false;
}

bool MemoryBus::LoadNdsRom(const std::filesystem::path& rom_path, std::string& error) {
    core::RomImage rom;
    if (!rom.Load(rom_path, error)) return false;
    std::vector<GameCard::DldiPatch> patches;
    if (dldi_enabled_) {
        nds::NdsCartridgeHeaderInfo header;
        std::string header_error;
        if (nds::InspectNdsCartridgeHeader(rom.data(), rom.size(), header, header_error)) {
            patches = BuildDldiPatches(rom, header);
        }
    }
    std::unique_ptr<DsiSdCard> card;
    if (!patches.empty()) {
        card = std::make_unique<DsiSdCard>();
        if (!dldi_image_.empty() && !card->Open(dldi_image_, error, dldi_write_back_)) return false;
    }
    nds_rom_ = std::move(rom);
    io_.card().SetDldiPatches(std::move(patches));
    dldi_sd_ = std::move(card);
    return true;
}

void MemoryBus::SetSlot2Accessory(core::Slot2Accessory accessory) {
    slot2_accessory_ = dsi_ ? core::Slot2Accessory::None : accessory;
    slide_ = {};
    slot2_ram_unlocked_ = false;
    rumble_latch_ = false;
    rumble_frames_ = 0;
    slot2_ram_.assign(slot2_accessory() == core::Slot2Accessory::MemoryExpansion ? 0x800000u : 0u, 0u);
    RefreshCpuMaps();
}

bool MemoryBus::LoadSlot2Rom(const std::filesystem::path& rom_path, std::string& error) {
    core::RomImage rom;
    if (!rom.Load(rom_path, error)) {
        return false;
    }
    // The cartridge brings its save chip (the same <rom>.sav GBA mode uses). EEPROMs are not
    // mapped in the DS slot, so only SRAM and FLASH games show their saves here.
    std::filesystem::path save_path = rom_path;
    save_path.replace_extension(".sav");
    ingba::Backup backup;
    if (!backup.Load(ingba::Backup::Detect(rom), save_path, error)) {
        return false;
    }
    rom.ReleasePages(); // looking for the save chip read all of it
    slot2_rom_ = std::move(rom);
    slot2_backup_ = std::move(backup);
    ResetSlot2Gpio();
    return true;
}

void MemoryBus::ClearNdsRom() {
    nds_rom_ = {};
    io_.card().SetDldiPatches({});
    dldi_sd_.reset();
}

void MemoryBus::ClearSlot2Rom() {
    slot2_rom_ = {};
    slot2_backup_ = ingba::Backup{};
    ResetSlot2Gpio();
}


void MemoryBus::ResetSlot2Gpio() noexcept {
    slot2_gpio_ = {};
    solar_.WritePins(ingba::SolarSensor::kReset); // the light stays as it is
    solar_.WritePins(0u);
}


uint8_t MemoryBus::ReadSlot2Gpio(uint32_t address) const noexcept {
    if ((address & 1u) != 0u) {
        return 0u; // bits 4-15 read as zero
    }
    const uint32_t port = (address - 0x080000C4u) / 2u;
    if (port != 0u) {
        return slot2_gpio_[port];
    }
    const uint32_t input = solar_.flag() ? ingba::SolarSensor::kFlag : 0u;
    return static_cast<uint8_t>((slot2_gpio_[0] & slot2_gpio_[1]) | (input & ~slot2_gpio_[1]));
}


void MemoryBus::WriteSlot2Gpio(uint32_t address, uint16_t value) noexcept {
    const uint32_t port = (address - 0x080000C4u) / 2u;
    slot2_gpio_[port] = static_cast<uint8_t>(value & (port == 2u ? 1u : 0x0Fu));
    if (port != 2u) {
        solar_.WritePins(static_cast<uint8_t>(slot2_gpio_[0] & slot2_gpio_[1])); // only driven lines reach the counter
    }
}


void MemoryBus::ResetMemory(bool warm) {
    rumble_frames_ = 0;
    rumble_latch_ = false;
    slot2_ram_unlocked_ = false;
    ResetSlot2Gpio();
    slide_ = {};
    if (!warm) std::fill(slot2_ram_.begin(), slot2_ram_.end(), 0u);
    arm7_main_ram_accessed_ = false;
    for (auto* region : {&main_ram_, &shared_wram_, &arm7_wram_, &itcm_, &dtcm_}) {
        std::fill(region->begin(), region->end(), 0u);
    }
    if (dsi_) {
        std::fill(dsi_->wram.begin(), dsi_->wram.end(), 0u);
        dsi_->slots = {};
        dsi_->windows = {};
        dsi_->protect = dsi_->rom = 0;
        dsi_->wram_enabled = true;
        main_ram_mask_ = kMainRamSize - 1u;
    }
    wramcnt_ = 3u; // Power-on: all shared WRAM belongs to the ARM7.
    cp15_.Reset();
    use_bios7_ = use_bios9_ = true;
    RefreshDirectRegions();
    RefreshCpuMaps();
    video_.Reset();
    gpu3d_.Reset();
    for (Engine2d& engine : engines_) {
        engine.Reset();
    }
    io_.Reset(warm);
    arm9_unmapped_ = {};
    arm7_unmapped_ = {};
}


uint8_t* MemoryBus::Arm9Pointer(uint32_t address, bool write, bool use_tcm) {
    // ITCM has priority over DTCM; neither is mirrored outside its virtual size.
    // A TCM in load mode only takes writes.
    if (use_tcm && cp15_.itcm_enabled() && (write || !cp15_.itcm_load_mode()) && address < cp15_.itcm_size()) {
        return &itcm_[address & (Cp15::kItcmPhysicalSize - 1u)];
    }
    if (use_tcm && cp15_.dtcm_enabled() && (write || !cp15_.dtcm_load_mode()) &&
        static_cast<uint32_t>(address - cp15_.dtcm_base()) < cp15_.dtcm_size()) {
        return &dtcm_[(address - cp15_.dtcm_base()) & (Cp15::kDtcmPhysicalSize - 1u)];
    }
    if (dsi_) {
        uint8_t* pointer = nullptr;
        if (DsiWramPointer(0, address, pointer)) {
            return pointer;
        }
        if ((address >> 24u) == 0x0Cu || (address >> 24u) == 0x0Du) {
            return main_ram_mask_ == kDsiMainRamSize - 1u ? &main_ram_[address & main_ram_mask_] : nullptr;
        }
    }
    switch (address >> 24u) {
    case 0x02u:
        return &main_ram_[address & main_ram_mask_];
    case 0x03u:
        switch (wramcnt_) {
        case 0u: return &shared_wram_[address & 0x7FFFu];
        case 1u: return &shared_wram_[0x4000u + (address & 0x3FFFu)];
        case 2u: return &shared_wram_[address & 0x3FFFu];
        default: return nullptr; // No WRAM allocated to the ARM9.
        }
    case 0x05u:
    case 0x06u:
    case 0x07u:
        return video_.CpuPointer(true, address);
    case 0x08u:
    case 0x09u:
        if (InSlot2Gpio(address) && Slot2GpioReadable()) return nullptr;
        return !write && Slot2CartridgeVisible() && !slot2_rom_.empty() && io_.Slot2Owner() == 0 ? const_cast<uint8_t*>(&slot2_rom_[(address - kSlot2Base) % slot2_rom_.size()]) : nullptr; // never for writes: the image may be a read-only mapping
    case 0xFFu: { // The 32 KiB BIOS region is not mirrored beyond itself.
        if (write || address - kArm9BiosBase >= (dsi_ ? ((dsi_->rom & 1u) ? 0x8000u : 0x10000u) : kArm9BiosRegionSize)) {
            return nullptr;
        }
        const uint8_t* base = !HasBios9() ? HleBios::Arm9Image() : bios9_.data();
        const size_t size = !HasBios9() ? HleBios::kArm9ImageSize : bios9_.size();
        return const_cast<uint8_t*>(&base[(address - kArm9BiosBase) % size]);
    }
    default:
        return nullptr;
    }
}


uint8_t* MemoryBus::Arm7Pointer(uint32_t address, bool write) {
    if (dsi_) {
        uint8_t* pointer = nullptr;
        if (DsiWramPointer(1, address, pointer)) {
            return pointer;
        }
        if ((address >> 24u) == 0x0Cu || (address >> 24u) == 0x0Du) {
            return main_ram_mask_ == kDsiMainRamSize - 1u ? &main_ram_[address & main_ram_mask_] : nullptr;
        }
    }
    switch (address >> 24u) {
    case 0x00u: {
        if (write) {
            return nullptr;
        }
        const uint8_t* base = !HasBios7() ? HleBios::Arm7Image() : bios7_.data();
        const size_t size = !HasBios7() ? HleBios::kArm7ImageSize : bios7_.size();
        return address < size && (!dsi_ || !(dsi_->rom & 0x100u) || address < 0x8000u) ? const_cast<uint8_t*>(&base[address]) : nullptr;
    }
    case 0x02u:
        return &main_ram_[address & main_ram_mask_];
    case 0x03u:
        if (address >= 0x03800000u) {
            return &arm7_wram_[address & (kArm7WramSize - 1u)];
        }
        switch (wramcnt_) {
        case 0u: return &arm7_wram_[address & (kArm7WramSize - 1u)]; // 0K shared: ARM7 WRAM mirrors.
        case 1u: return &shared_wram_[address & 0x3FFFu];
        case 2u: return &shared_wram_[0x4000u + (address & 0x3FFFu)];
        default: return &shared_wram_[address & 0x7FFFu];
        }
    case 0x06u:
        return video_.CpuPointer(false, address); // VRAM C/D in ARM7 mode
    case 0x08u:
    case 0x09u:
        if (InSlot2Gpio(address) && Slot2GpioReadable()) return nullptr;
        return !write && Slot2CartridgeVisible() && !slot2_rom_.empty() && io_.Slot2Owner() == 1 ? const_cast<uint8_t*>(&slot2_rom_[(address - kSlot2Base) % slot2_rom_.size()]) : nullptr; // never for writes: the image may be a read-only mapping
    default:
        return nullptr;
    }
}


uint32_t MemoryBus::AccessCycles(bool arm9, uint32_t address, uint32_t width, bool sequential, bool code) const {
    // NDS9: TCM runs at the full 66 MHz.
    if (arm9 && cp15_.itcm_enabled() && address < cp15_.itcm_size()) {
        return 1u;
    }
    if (arm9 && !code && cp15_.dtcm_enabled() && address - cp15_.dtcm_base() < cp15_.dtcm_size()) {
        return 1u;
    }
    return RegionCycles(arm9, address >> 24u, width == 4u, sequential, code);
}


void MemoryBus::RefreshCpuMaps() {
    arm7_times_.main_ram_accessed = dsi_ ? &arm7_main_ram_accessed_ : nullptr;
    cp15_.RefreshCacheable();
    arm9_times_.caches = &cp15_.caches();
    cp15_.caches().code.last = cp15_.caches().data.last = 0u; // it may be uncached or under a TCM now
    // Index 0Fh stands for the BIOS at FFFF0000h (the table uses address bits 24-27).
    for (uint32_t region = 0u; region < 16u; ++region) {
        for (int code = 0; code < 2; ++code) {
            for (int sequential = 0; sequential < 2; ++sequential) {
                for (int wide = 0; wide < 2; ++wide) {
                    const uint32_t full_region = region == 0xFu ? 0xFFu : region;
                    arm9_times_.cost[region][code][sequential][wide] = static_cast<uint8_t>(
                        RegionCycles(true, full_region, wide != 0, sequential != 0, code != 0));
                    arm7_times_.cost[region][code][sequential][wide] = static_cast<uint8_t>(
                        RegionCycles(false, full_region, wide != 0, sequential != 0, code != 0));
                }
            }
        }
    }
    arm9_times_.itcm_end = cp15_.itcm_enabled() ? static_cast<uint32_t>(std::min<uint64_t>(cp15_.itcm_size(), 0xFFFFFFFFu)) : 0u;
    arm9_times_.dtcm_base = cp15_.dtcm_base();
    arm9_times_.dtcm_size = cp15_.dtcm_enabled() ? static_cast<uint32_t>(std::min<uint64_t>(cp15_.dtcm_size(), 0xFFFFFFFFu)) : 0u;

    tcm_.itcm_write_end = cp15_.itcm_enabled() ? cp15_.itcm_size() : 0u;
    tcm_.itcm_read_end = cp15_.itcm_load_mode() ? 0u : tcm_.itcm_write_end;
    tcm_.dtcm_base = cp15_.dtcm_base();
    tcm_.dtcm_write_size = cp15_.dtcm_enabled() ? cp15_.dtcm_size() : 0u;
    tcm_.dtcm_read_size = cp15_.dtcm_load_mode() ? 0u : tcm_.dtcm_write_size;
    tcm_.revision = cp15_.map_revision();
    RefreshArm9Pages();
    ++arm7_fast_.revision;
}


bool MemoryBus::Arm9MainRamCodeBlocked(uint32_t pc) const noexcept {
    if (!dsi_ || !arm7_main_ram_accessed_ || (pc >> 24u) != 2u ||
        (io_.MainRamPriority() != 1)) {
        return false;
    }
    const auto& cache = cp15_.caches();
    if ((cache.cacheable[(pc >> 12u) & 0xFFFu] & arm::CacheModel::kCacheCode) != 0u) {
        const uint32_t tag = (pc & ~31u) | arm::CacheTags<64u>::kValid;
        for (uint32_t way : cache.code.lines[(pc >> 5u) & 63u]) {
            if (way == tag) return false;
        }
    }
    return true;
}

uint32_t MemoryBus::RegionCycles(bool arm9, uint32_t region, bool wide, bool sequential, bool code) const {
    // 8-bit accesses time like 16-bit ones.
    if (!arm9) {
        // NDS7 table (33 MHz units). Main RAM always pays the 3-wait nonsequential penalty.
        switch (region) {
        case 0x02u: return sequential ? (wide ? 2u : 1u) : (wide ? (code ? 9u : 10u) : (code ? 8u : 9u));
        case 0x05u:
        case 0x06u: return wide ? 2u : 1u;
        case 0x08u:
        case 0x09u: return sequential ? (wide ? 12u : 6u) : (wide ? (code ? 16u : 15u) : (code ? 10u : 9u));
        case 0x0Au: return sequential ? 10u : 9u;
        default: return 1u; // BIOS, WRAM, I/O, OAM
        }
    }
    // NDS9, uncached; arm::CacheModel times cached memory.
    if (code) {
        // Opcode fetches are always nonsequential 32-bit with the 3-wait penalty (a Thumb opcode costs half).
        uint32_t bus = 4u; // WRAM, BIOS, I/O, OAM
        switch (region) {
        case 0x02u: bus = 9u; break;
        case 0x05u:
        case 0x06u: bus = 5u; break;
        case 0x08u:
        case 0x09u: bus = 19u; break;
        default: break;
        }
        return wide ? bus * 2u : bus; // ARM9 cycles: x2 for 32 bits, x1 for half of a 32-bit fetch
    }
    uint32_t bus = sequential ? 1u : 4u; // WRAM, BIOS, I/O, OAM
    switch (region) {
    case 0x02u: bus = sequential ? (wide ? 2u : 1u) : (wide ? 10u : 9u); break;
    case 0x05u:
    case 0x06u: bus = sequential ? (wide ? 2u : 1u) : (wide ? 5u : 4u); break;
    case 0x08u:
    case 0x09u: bus = sequential ? (wide ? 12u : 6u) : (wide ? 19u : 13u); break;
    case 0x0Au: bus = sequential ? 10u : 13u; break;
    default: break;
    }
    return bus * 2u;
}


uint32_t MemoryBus::Read(bool arm9, uint32_t address, uint32_t size, bool use_tcm) const {
    if ((address & (size - 1u)) != 0u) {
        uint32_t value = 0u;
        for (uint32_t i = 0u; i < size; ++i) {
            value |= Read(arm9, address + i, 1u, use_tcm) << (8u * i);
        }
        return value;
    }
    // Memory reads never modify state; I/O reads can (FIFO pops), as on hardware.
    auto& self = const_cast<MemoryBus&>(*this);
    if (const uint8_t* bytes = arm9 ? self.Arm9Pointer(address, false, use_tcm) : self.Arm7Pointer(address, false)) {
        // Little-endian host; an aligned access stays inside its (word-multiple) backing store.
        uint32_t value = 0u;
        std::memcpy(&value, bytes, size);
        return value;
    }

    if ((address >> 24u) == 0x08u || (address >> 24u) == 0x09u) {
        // Slot-2 ROM with no cartridge (a cartridge is mapped above): the floating AD lines read back
        // each halfword's address / 2 (GBATEK "DS Cart Rumble Pak"). The CPU without the slot reads 00h.
        if (self.io_.Slot2Owner() != (arm9 ? 0 : 1)) {
            return 0u;
        }
        if (InSlot2Gpio(address) && Slot2GpioReadable()) { // a word at C8h ends in ROM
            uint32_t value = 0u;
            for (uint32_t lane = 0u; lane < size; ++lane) {
                const uint32_t at = address + lane;
                value |= static_cast<uint32_t>(InSlot2Gpio(at) ? ReadSlot2Gpio(at) : slot2_rom_[(at - kSlot2Base) % slot2_rom_.size()]) << (lane * 8u);
            }
            return value;
        }
        const auto accessory = slot2_accessory();
        if (accessory == core::Slot2Accessory::Slide) {
            const uint32_t halfwords = slide_.Read(address & ~1u) | (uint32_t{slide_.Read((address & ~1u) + 2u)} << 16u);
            return (halfwords >> ((address & 1u) * 8u)) & (0xFFFFFFFFu >> ((4u - size) * 8u));
        }
        if (accessory == core::Slot2Accessory::MemoryExpansion) {
            uint32_t value = 0;
            // Read-only option-pak identification; normal ROM space is pulled high.
            constexpr std::array<uint8_t, 16> header = {0xFF,0xFF,0,0,0,0x24,0x24,0x24,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x7F};
            for (uint32_t lane = 0; lane < size; ++lane) {
                const uint32_t at = address + lane;
                uint8_t byte = 0xFF;
                if (at >= 0x080000B0u && at < 0x080000C0u) byte = header[at - 0x080000B0u];
                else if (at == 0x0801FFFFu) byte = 0x7F;
                else if (at == 0x08240002u || at == 0x08240003u) byte = 0x00; // DS Browser expects <= 6 here before enabling RAM
                else if (at >= 0x09000000u && at < 0x09800000u && slot2_ram_unlocked_) byte = slot2_ram_[at - 0x09000000u];
                value |= uint32_t(byte) << (lane * 8);
            }
            return value;
        }
        if (accessory == core::Slot2Accessory::GuitarGrip) {
            const uint32_t halfwords = 0xF9FFF9FFu;
            return (halfwords >> ((address & 1u) * 8u)) & (size == 1u ? 0xFFu : size == 2u ? 0xFFFFu : 0xFFFFFFFFu);
        }
        if (accessory == core::Slot2Accessory::Paddle) {
            const uint32_t halfwords = 0xEFFFEFFFu; // ID 0Fh pulled high
            return (halfwords >> ((address & 1u) * 8u)) & (size == 1u ? 0xFFu : size == 2u ? 0xFFFFu : 0xFFFFFFFFu);
        }
        if (accessory == core::Slot2Accessory::EasyPiano) {
            // Verified on Easy Piano (USA): ROM halfwords return E7FFh (ID 07h), and 09FFFFFEh clears
            // bits 0..10 for C..A# and bits 13..14 for B and high C (skipping ID bits 11..12).
            const uint32_t base = address & ~1u;
            const auto piano_half = [this](uint32_t at) -> uint16_t {
                if (at != 0x09FFFFFEu) return 0xE7FFu;
                return static_cast<uint16_t>(0xE7FFu & ~((piano_keys_ & 0x7FFu) | ((piano_keys_ & 0x1800u) << 2u)));
            };
            const uint32_t halfwords = uint32_t{piano_half(base)} | (uint32_t{piano_half(base + 2u)} << 16u);
            return (halfwords >> ((address & 1u) * 8u)) & (0xFFFFFFFFu >> ((4u - size) * 8u));
        }
        const uint32_t id_mask = accessory == core::Slot2Accessory::RumblePak ? 0xFFFDu
            : accessory == core::Slot2Accessory::MotionPak ? 0xFFFCu : 0xFFFFu;
        const uint32_t halfwords = ((address >> 1u) & id_mask) | ((((address + 2u) >> 1u) & id_mask) << 16u);
        return (halfwords >> ((address & 1u) * 8u)) & (size == 1u ? 0xFFu : size == 2u ? 0xFFFFu : 0xFFFFFFFFu);
    }
    if ((address >> 24u) == kSlot2RamRegion) {
        // GBA slot SRAM/FLASH, an 8-bit bus repeated every 64 KiB: the byte fills every lane. The CPU
        // without the slot reads 00h; an empty slot reads FFh (GBATEK "GBA Slot").
        if (self.io_.Slot2Owner() != (arm9 ? 0 : 1)) {
            return 0u;
        }
        const auto accessory = slot2_accessory();
        if (accessory == core::Slot2Accessory::GuitarGrip) {
            // Active-low bits 3..6 = Blue, Yellow, Red, Green frets; other bits 1.
            const uint8_t byte = static_cast<uint8_t>(~((guitar_frets_ & 0x0Fu) << 3u));
            return byte * (size == 1u ? 1u : size == 2u ? 0x0101u : 0x01010101u);
        }
        if (accessory == core::Slot2Accessory::Paddle) {
            const uint16_t val = static_cast<uint16_t>(paddle_pos_ & 0x0FFFu);
            if (size == 1u) return (address & 1u) ? static_cast<uint8_t>(val >> 8u) : static_cast<uint8_t>(val);
            return size == 2u ? val : (uint32_t(val) | (uint32_t(val) << 16u));
        }
        if (accessory == core::Slot2Accessory::MotionPak) {
            const uint16_t ax = static_cast<uint16_t>(std::clamp(0x0800 + slot2_motion_x_ * 8, 0, 0x0FFF));
            const uint16_t ay = static_cast<uint16_t>(std::clamp(0x0800 + slot2_motion_y_ * 8, 0, 0x0FFF));
            const uint16_t az = 0x0A00u; // ~1g resting
            const uint32_t off = address & 7u;
            const uint16_t word = off < 2u ? ax : off < 4u ? ay : az;
            if (size == 1u) return (off & 1u) ? static_cast<uint8_t>(word >> 8u) : static_cast<uint8_t>(word);
            return size == 2u ? word : (uint32_t(word) | (uint32_t(ay) << 16u));
        }
        const uint8_t byte = (!Slot2CartridgeVisible() || slot2_rom_.empty()) ? 0xFFu : slot2_backup_.Read8(address & 0xFFFFu);
        return byte * (size == 1u ? 1u : size == 2u ? 0x0101u : 0x01010101u);
    }
    const bool io = (address >> 24u) == kIoRegion;
    const uint32_t mask = LaneMask(address, size);
    uint32_t word = 0u;
    if (io && self.io_.ReadWord(arm9 ? 0 : 1, address & ~3u, mask, word)) {
        return (word & mask) >> ((address & 3u) * 8u);
    }
    auto& log = arm9 ? arm9_unmapped_ : arm7_unmapped_;
    AccessLog::Count(log.reads, io ? address : (address & 0xFFFF0000u));
    return 0u; // Undefined I/O reads as zero on the DS.
}


void MemoryBus::Write(bool arm9, uint32_t address, uint32_t value, uint32_t size, bool use_tcm) {
    if ((address & (size - 1u)) != 0u) {
        for (uint32_t i = 0u; i < size; ++i) {
            Write(arm9, address + i, (value >> (8u * i)) & 0xFFu, 1u, use_tcm);
        }
        return;
    }
    if (arm9 && size == 1u && (address >> 24u) >= 0x05u && (address >> 24u) <= 0x07u) {
        return; // The ARM9 cannot write single bytes to palette, VRAM, or OAM.
    }
    if (uint8_t* bytes = arm9 ? Arm9Pointer(address, true, use_tcm) : Arm7Pointer(address, true)) {
        std::memcpy(bytes, &value, size);
        return;
    }

    if ((address >> 24u) == 0x08u || (address >> 24u) == 0x09u) {
        if (dsi_ || io_.Slot2Owner() != (arm9 ? 0 : 1) || size == 1u) return;
        if (HasSolarSensor()) {
            for (uint32_t lane = 0u; lane < size; lane += 2u) {
                if (InSlot2Gpio(address + lane)) {
                    WriteSlot2Gpio(address + lane, static_cast<uint16_t>(value >> (lane * 8u)));
                }
            }
            return;
        }
        const auto accessory = slot2_accessory();
        if (accessory == core::Slot2Accessory::Slide) {
            for (uint32_t lane = 0; lane < size; lane += 2u) {
                slide_.Write(static_cast<uint16_t>(value >> (lane * 8u)));
            }
        } else if (accessory == core::Slot2Accessory::RumblePak) {
            // AD1 drives a spring actuator: changes produce pulses, a steady level does not.
            for (uint32_t lane = 0; lane < size; lane += 2) {
                const bool next = ((value >> (lane * 8)) & 2u) != 0;
                if (next != rumble_latch_) rumble_frames_ = 3;
                rumble_latch_ = next;
            }
        } else if (accessory == core::Slot2Accessory::MemoryExpansion) {
            for (uint32_t lane = 0; lane < size; lane += 2) {
                const uint32_t at = address + lane;
                const uint16_t half = static_cast<uint16_t>(value >> (lane * 8));
                if (at == 0x08240000u) slot2_ram_unlocked_ = half == 1u;
                else if (at >= 0x09000000u && at < 0x09800000u && slot2_ram_unlocked_) {
                    slot2_ram_[at - 0x09000000u] = static_cast<uint8_t>(half);
                    slot2_ram_[at - 0x09000000u + 1] = static_cast<uint8_t>(half >> 8);
                }
            }
        }
        return;
    }
    if ((address >> 24u) == kSlot2RamRegion) {
        if (io_.Slot2Owner() == (arm9 ? 0 : 1) && Slot2CartridgeVisible() && !slot2_rom_.empty()) {
            slot2_backup_.Write8(address & 0xFFFFu, static_cast<uint8_t>(value)); // one byte reaches the 8-bit bus
        }
        return;
    }
    const bool io = (address >> 24u) == kIoRegion;
    const uint32_t shift = (address & 3u) * 8u;
    if (io && io_.WriteWord(arm9 ? 0 : 1, address & ~3u, size == 4u ? value : (value << shift), LaneMask(address, size))) {
        return;
    }
    auto& log = arm9 ? arm9_unmapped_ : arm7_unmapped_;
    AccessLog::Count(log.writes, io ? address : (address & 0xFFFF0000u));
}


void MemoryBus::SyncState(core::StateStream& s) {
    s.Tag("DSMB");
    s.Identity(nds_rom_);
    s.Identity(slot2_rom_);
    s.Buffer(main_ram_);
    s.Buffer(shared_wram_);
    s.Buffer(arm7_wram_);
    s.Buffer(itcm_);
    s.Buffer(dtcm_);
    s.Value(wramcnt_);
    cp15_.SyncState(s);
    video_.SyncState(s);
    gpu3d_.SyncState(s);
    engines_[0].SyncState(s);
    engines_[1].SyncState(s);
    io_.SyncState(s);
    slot2_backup_.SyncState(s);
    if (s.version() >= core::StateStream::kSlot2AccessoryVersion) {
        s.Tag("SL2A");
        s.Value(slot2_accessory_);
        const auto last = s.version() >= core::StateStream::kDsPeripheralsVersion
            ? core::Slot2Accessory::Slide : core::Slot2Accessory::EasyPiano;
        s.Require(slot2_accessory_ >= core::Slot2Accessory::Auto && slot2_accessory_ <= last);
        s.Value(slot2_ram_unlocked_);
        s.Value(rumble_latch_);
        s.Value(rumble_frames_);
        s.Require(rumble_frames_ <= 3);
        if (s.loading() && s.ok()) slot2_ram_.resize(slot2_accessory() == core::Slot2Accessory::MemoryExpansion ? 0x800000u : 0u);
        s.Buffer(slot2_ram_);
    } else if (s.loading()) {
        slot2_ram_unlocked_ = false;
        rumble_latch_ = false;
        rumble_frames_ = 0;
        std::fill(slot2_ram_.begin(), slot2_ram_.end(), 0u);
    }
    if (s.version() >= core::StateStream::kSlot2GpioVersion) {
        s.Tag("SL2G");
        s.Value(slot2_gpio_);
        s.Require(slot2_gpio_[0] <= 0x0Fu && slot2_gpio_[1] <= 0x0Fu && slot2_gpio_[2] <= 1u);
        solar_.SyncState(s);
    } else if (s.loading()) {
        ResetSlot2Gpio();
    }
    if (!dsi_ && s.version() >= core::StateStream::kDsPeripheralsVersion) {
        s.Tag("DSPH");
        s.Value(paddle_pos_);
        s.Require(paddle_pos_ <= 0x0FFFu);
        slide_.SyncState(s);
        bool patched = dldi_patched();
        s.Value(patched);
        s.Require(patched == dldi_patched());
        if (patched && s.ok()) dldi_sd_->SyncState(s);
    } else if (s.loading()) {
        slide_ = {};
    }
    if (dsi_) {
        s.Tag("TWLM");
        s.Buffer(dsi_->wram);
        s.Value(dsi_->slots);
        s.Value(dsi_->windows);
        s.Value(dsi_->protect);
        s.Value(dsi_->rom);
        s.Value(dsi_->wram_enabled);
        dsi_->nand.SyncState(s);
        if (s.version() >= core::StateStream::kDsiSdVersion) dsi_->sd.SyncState(s);
        // Older states carry no SD sectors; retain the configured card and its image attachment.
        s.Value(main_ram_mask_);
        s.Require(main_ram_mask_ == kMainRamSize - 1u || main_ram_mask_ == kDsiMainRamSize - 1u);
        if (s.version() >= core::StateStream::kDsiArbitrationVersion) {
            s.Value(arm7_main_ram_accessed_);
        } else if (s.loading()) {
            arm7_main_ram_accessed_ = false;
        }
    }
    if (s.loading()) {
        RefreshDirectRegions();
        RefreshCpuMaps();
    }
}


// The CPUs wait, and take their interrupts, inside the BIOS. No two of them have that code in the same place, so a state only
// goes on in the BIOS it was made with.
void MemoryBus::SyncBios(core::StateStream& s, uint32_t pc9, uint32_t pc7) {
    using core::StateStream;
    const uint64_t own7 = StateStream::BiosId(bios7_);
    const uint64_t own9 = StateStream::BiosId(bios9_);
    uint64_t file7 = HasBios7() ? own7 : 0u;
    uint64_t file9 = HasBios9() ? own9 : 0u;
    if (s.version() >= StateStream::kBiosVersion) {
        s.Value(file7);
        s.Value(file9);
        if (!s.loading()) {
            return;
        }
    } else {
        // Older states do not say. Most often the ARM7 waits in its BIOS, and that settles it: the built-in one ends at 200h,
        // where a console's still has the card encryption's tables. The ARM9's real one has code in both places; people have both files or none.
        // States without BIOS IDs predate the progressive copy routine. Their
        // replacement image ended at 204h; retain that boundary for detection.
        constexpr uint32_t legacy_hle_end = 0x204u;
        const auto needs_file = [legacy_hle_end](uint32_t offset, uint32_t size) { return offset >= legacy_hle_end && offset < size; };
        const bool built_in = pc7 >= 0x40u && pc7 < legacy_hle_end;
        file7 = needs_file(pc7, HleBios::kArm7ImageSize) ? std::max<uint64_t>(own7, 1u) : built_in ? 0u : own7;
        file9 = needs_file(pc9 - kArm9BiosBase, kArm9BiosRegionSize) ? std::max<uint64_t>(own9, 1u) : built_in ? 0u : own9;
    }
    if ((file7 != 0u && file7 != own7) || (file9 != 0u && file9 != own9)) {
        s.Fail("this state was made with DS BIOS files and needs the same ones. Select them in Settings > BIOS files and restart the game");
        return;
    }
    use_bios7_ = file7 != 0u;
    use_bios9_ = file9 != 0u;
    RefreshDirectRegions();
}

} // namespace emugbds::inds
