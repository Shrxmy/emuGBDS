#include "AppWindow.h"

#include <charconv>

namespace emugbds::frontend {
namespace {

constexpr uint32_t kRowBytes = 16u;

std::string Format(const char* format, double value) {
    char text[64];
    std::snprintf(text, sizeof(text), format, value);
    return text;
}

std::string MemoryText(const std::optional<uint64_t>& bytes) {
    return bytes ? Format("%.1f MiB", static_cast<double>(*bytes) / (1024.0 * 1024.0)) : "Not available";
}

} // namespace

// Plain memory only. I/O registers are left out: reading some of them changes what the game sees.
const std::vector<MemoryRegion>& MemoryRegions(bool gba, bool gb) {
    static const std::vector<MemoryRegion> kGb = {{"WRAM", true, 0xC000, 0x2000}, {"HRAM", true, 0xFF80, 0x7F}};
    if (gb) return kGb;
    static const std::vector<MemoryRegion> kGba = {
        {"EWRAM", true, 0x02000000u, 0x40000u},
        {"IWRAM", true, 0x03000000u, 0x8000u},
        {"Palette", true, 0x05000000u, 0x400u},
        {"VRAM", true, 0x06000000u, 0x18000u},
        {"OAM", true, 0x07000000u, 0x400u},
    };
    static const std::vector<MemoryRegion> kDs = {
        {"Main RAM", true, 0x02000000u, 0x400000u},
        {"ARM7 WRAM", false, 0x03800000u, 0x10000u},
        {"Palettes", true, 0x05000000u, 0x800u},
        {"Engine A BG VRAM", true, 0x06000000u, 0x80000u},
        {"Engine B BG VRAM", true, 0x06200000u, 0x20000u},
        {"Engine A OBJ VRAM", true, 0x06400000u, 0x40000u},
        {"Engine B OBJ VRAM", true, 0x06600000u, 0x20000u},
        {"LCDC VRAM", true, 0x06800000u, 0xA4000u},
        {"OAM", true, 0x07000000u, 0x800u},
    };
    return gba ? kGba : kDs;
}


// `region` is one of the running console's. The caller holds game_mutex_, as everything drawn does.
std::optional<uint8_t> App::ReadMemory(const MemoryRegion& region, uint32_t offset) const {
    if (!session_ || offset >= region.size) {
        return std::nullopt;
    }
    const uint32_t address = region.base + offset;
    if (ShowingGb()) return session_->gb().core().bus().Read8(static_cast<uint16_t>(address));
    if (session_->kernel().active_mode() == core::EmuMode::GBA) {
        return session_->gba().core().bus().Read8(address);
    }
    const uint8_t* byte = session_->ds().core().memory().DebugPeek(region.arm9, address);
    return byte != nullptr ? std::optional<uint8_t>(*byte) : std::nullopt;
}


// "02000000  00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F  ................"
std::string App::MemoryRow(const MemoryRegion& region, uint32_t row) const {
    char part[16];
    std::snprintf(part, sizeof(part), "%08X ", region.base + row * kRowBytes);
    std::string text = part;
    std::string letters;
    for (uint32_t i = 0u; i < kRowBytes; ++i) {
        const std::optional<uint8_t> byte = ReadMemory(region, row * kRowBytes + i);
        std::snprintf(part, sizeof(part), byte ? "%02X" : "--", byte ? static_cast<unsigned>(*byte) : 0u);
        text += i % 8u == 0u ? "  " : " ";
        text += part;
        letters += byte && *byte >= 0x20u && *byte < 0x7Fu ? static_cast<char>(*byte) : byte ? '.' : ' ';
    }
    return text + "   " + letters;
}


// Finds the region by itself. False: that is no address, or nothing that is shown here.
bool App::GoToMemory(const std::string& text) {
    uint32_t address = 0u;
    const char* const end = text.data() + text.size();
    const auto [stop, problem] = std::from_chars(text.data(), end, address, 16);
    if (!session_ || problem != std::errc() || stop != end) {
        return false;
    }
    const bool gba = session_->kernel().active_mode() == core::EmuMode::GBA;
    const std::vector<MemoryRegion>& regions = MemoryRegions(gba, ShowingGb());
    for (size_t i = 0u; i < regions.size(); ++i) {
        if (address - regions[i].base < regions[i].size) {
            memory_region_[gba ? 0u : 1u] = i;
            memory_marked_ = address;
            memory_scroll_ = (address - regions[i].base) / kRowBytes;
            return true;
        }
    }
    return false;
}


void App::DrawMemoryWindow() {
    if (!show_memory_) {
        return;
    }
    if (!BeginDialog("Memory viewer", &show_memory_, ImVec2(640.0f, 460.0f))) {
        ImGui::End();
        return;
    }
    if (!session_) {
        ImGui::TextDisabled("No game running.");
        ImGui::End();
        return;
    }
    const bool gba = session_->kernel().active_mode() == core::EmuMode::GBA;
    const std::vector<MemoryRegion>& regions = MemoryRegions(gba, ShowingGb());
    size_t& index = memory_region_[gba ? 0u : 1u];
    if (index >= regions.size()) index = 0;
    ImGui::SetNextItemWidth(Px(190.0f));
    if (ImGui::BeginCombo("##region", regions[index].name)) {
        for (size_t i = 0u; i < regions.size(); ++i) {
            if (ImGui::Selectable(regions[i].name, i == index)) {
                index = i;
                memory_scroll_ = 0u;
                memory_bad_address_ = false;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Px(110.0f));
    bool go = ImGui::InputTextWithHint("##address", "Address (hex)", memory_address_.data(), memory_address_.size(),
        ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::SameLine();
    go |= ImGui::Button("Go");
    if (go) {
        memory_bad_address_ = !GoToMemory(memory_address_.data());
    }
    const MemoryRegion& region = regions[index];
    if (memory_bad_address_) {
        ImGui::TextColored(ErrorColor(), "That address is not in any region of this list.");
    } else {
        const bool gb = ShowingGb();
        ImGui::TextDisabled("%s, %08X to %08X. Read-only.%s", gb ? "GB" : gba ? "GBA" : region.arm9 ? "DS, ARM9" : "DS, ARM7", region.base,
            region.base + region.size - 1u, (gba || gb) ? "" : " -- : no memory mapped there now.");
    }

    ImGui::PushFont(mono_font_);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, Px(3.0f)));
    if (ImGui::BeginChild("##rows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
        const float height = ImGui::GetTextLineHeightWithSpacing();
        if (const std::optional<uint32_t> row = std::exchange(memory_scroll_, std::nullopt)) {
            ImGui::SetScrollY(static_cast<float>(*row) * height);
        }
        ImGuiListClipper clipper; // only the rows in sight are read
        clipper.Begin(static_cast<int>((region.size + kRowBytes - 1u) / kRowBytes), height);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const uint32_t first = region.base + static_cast<uint32_t>(i) * kRowBytes;
                ImGui::PushID(i);
                if (ImGui::Selectable("##row", memory_marked_ && *memory_marked_ - first < kRowBytes)) {
                    memory_marked_ = first;
                }
                ImGui::SameLine();
                ImGui::TextUnformatted(MemoryRow(region, static_cast<uint32_t>(i)).c_str()); // not as a label: memory may hold "##"
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopFont();
    ImGui::End();
}


std::string App::PowerText(SDL_PowerState state, int percent) {
    const std::string charge = percent >= 0 ? std::to_string(percent) + "%" : "charge unknown";
    switch (state) {
    case SDL_POWERSTATE_ON_BATTERY: return "On battery, " + charge;
    case SDL_POWERSTATE_CHARGING: return "Plugged in, charging, " + charge;
    case SDL_POWERSTATE_CHARGED: return "Plugged in, " + charge;
    case SDL_POWERSTATE_NO_BATTERY: return "Plugged in, no battery";
    default: return "Not available";
    }
}


// Only called while its part of the panel is open, so nothing is measured otherwise.
void App::DrawMonitor() {
    const double now = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
    if (monitor_.Due(now)) {
        monitor_.Add(ReadProcessUsage(), now);
        int percent = -1;
        const SDL_PowerState state = SDL_GetPowerInfo(nullptr, &percent);
        power_ = PowerText(state, percent);
    }
    const ProcessUsage& usage = monitor_.usage();
    const auto table = [](const char* id, const std::vector<std::array<std::string, 3>>& rows) {
        if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_RowBg)) {
            return;
        }
        ImGui::TableSetupColumn("##name", ImGuiTableColumnFlags_WidthFixed, Px(130.0f));
        ImGui::TableSetupColumn("##value", ImGuiTableColumnFlags_WidthStretch);
        for (const auto& [name, value, tip] : rows) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", name.c_str());
            if (!tip.empty()) {
                ImGui::SetItemTooltip("%s", tip.c_str());
            }
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", value.c_str());
        }
        ImGui::EndTable();
    };

    if (session_) {
        const std::string none = "Not measured yet";
        table("game_usage", {
            {"Speed", paused_ ? "Paused" : Format("%.0f%%", fps_ / kFrameRate * 100.0) + Format(", %.1f fps", fps_), "100% is the console's own speed"},
            {"Frame time", paused_ ? "Paused" : shown_average_ms_ > 0.0 ? Format("%.1f ms", shown_average_ms_) + Format(", longest %.1f ms", shown_longest_ms_) : none,
                "Of the last second at normal speed"},
            {"1% low", frame_stats_.frames() != 0u ? Format("%.1f fps", frame_stats_.low_fps(0.01)) + Format(", average %.1f fps", frame_stats_.average_fps()) : none,
                "The slowest hundredth of all frames since the game started"},
            {"Sound buffer", audio_failed_ ? "No sound device" : paused_ ? "Paused" :
                Format("%.0f ms", audio_level_ * 1000.0) + Format(" of %.0f ms", 1000.0 * kAudioQueueTargetBytes / (kSampleBytes * kSampleRate)) + ", " +
                    std::to_string(underruns_) + (underruns_ == 1u ? " gap" : " gaps"),
                "Sound waiting to be played, how much is aimed for, and how often it ran out"},
        });
    }
    const std::optional<double> share = monitor_.cpu_share();
    table("pc_usage", {
        {"CPU", share ? Format("%.1f%%", *share * 100.0) + Format(" of this PC (%.2f processors)", *share * usage.processors)
            : usage.cpu_seconds && usage.processors > 0 ? "Measuring..." : "Not available", ""},
        {"Working set", MemoryText(usage.working_set), "Physical memory in use, with what is shared with other programs"},
        {"Peak working set", MemoryText(usage.peak_working_set), "The most since emuGBDS started"},
        {"Private bytes", MemoryText(usage.private_bytes), "Memory that belongs to emuGBDS alone, in RAM or the page file"},
        {"Power", power_, ""},
    });
    ImGui::PushTextWrapPos(0.0f);
    if (usage.processors > 0) {
        ImGui::TextDisabled("CPU: all %d logical processors together are 100%%, so one fully busy one is %.1f%%.", usage.processors, 100.0 / usage.processors);
    }
    const auto plot = [](const char* id, const char* name, const std::vector<float>& history) {
        if (history.size() < 2u) {
            return;
        }
        const float top = *std::max_element(history.begin(), history.end()) * 1.25f; // from zero, or a wobble would look like a leak
        ImGui::TextDisabled("%s, last %d s, 0 to %.0f MiB", name, static_cast<int>(history.size()), top);
        ImGui::PlotLines(id, history.data(), static_cast<int>(history.size()), 0, nullptr, 0.0f, top, ImVec2(-1.0f, Px(44.0f)));
    };
    plot("##working_set", "Working set", monitor_.working_set());
    plot("##private_bytes", "Private bytes", monitor_.private_bytes());
    ImGui::TextDisabled("Read once a second while this is open. Nothing is written to a file.");
    ImGui::PopTextWrapPos();
}

} // namespace emugbds::frontend
