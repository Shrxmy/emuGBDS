// Optional local-ROM smoke test. Pass a disposable ROM copy and an optional boot ROM copy.
#include "emugbds/ingb/Core.h"
#include <algorithm>
#include <iostream>
#include <set>

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) { std::cerr << "Usage: emugbds_gb_smoke <disposable.gbc> [cgb_boot.bin]\n"; return 2; }
    emugbds::ingb::Core gb;
    std::string error;
    if (!gb.LoadRom(std::filesystem::path(argv[1]), error) || (argc == 3 && !gb.LoadBootRom(std::filesystem::path(argv[2]), error))) {
        std::cerr << error << '\n'; return 1;
    }
    // There is no reason for a rendering/audio check to write cartridge RAM or RTC files.
    gb.DetachSaveFile(); gb.Reset();
    uint64_t pairs = 0, nonzero = 0, changes = 0, colorful = 0;
    unsigned unmap_frame = 0, min_pairs = 10000, max_pairs = 0;
    emugbds::ingb::Ppu::Frame previous{};
    std::set<uint32_t> colors;
    for (unsigned frame = 0; frame < 900; ++frame) {
        if (!gb.RunFrame(error) || gb.cpu().locked()) {
            std::cerr << "Frame " << frame << ": " << error << '\n'; return 1;
        }
        if (!gb.bus().boot_mapped() && unmap_frame == 0) { unmap_frame = frame + 1; }
        const unsigned count = static_cast<unsigned>(gb.samples().size() / 2);
        pairs += count; min_pairs = std::min(min_pairs, count); max_pairs = std::max(max_pairs, count);
        nonzero += std::count_if(gb.samples().begin(), gb.samples().end(), [](int16_t v) { return v != 0; });
        if (gb.frame() != previous) { ++changes; previous = gb.frame(); }
        for (const auto pixel : gb.frame()) {
            colors.insert(pixel);
            if ((pixel & 255) != ((pixel >> 8) & 255) || (pixel & 255) != ((pixel >> 16) & 255)) { ++colorful; }
        }
    }
    std::cout << "frames=900 boot_unmapped_frame=" << unmap_frame << " locks=" << gb.cpu().locked()
        << " dimensions=160x144 changed_frames=" << changes << " colors=" << colors.size()
        << " colorful_pixels=" << colorful << " stereo_pairs=" << pairs
        << " pairs_per_frame=" << min_pairs << ".." << max_pairs << " nonzero_samples=" << nonzero << '\n';
    return unmap_frame != 0 && changes > 10 && colors.size() > 4 && colorful != 0 && nonzero != 0 && pairs > 490000 && pairs < 498000 ? 0 : 1;
}
