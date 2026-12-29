#include "AppWindow.h"

#include <cmath>
#include <cstdlib>
#include <ctime>

namespace emugbds::frontend {
namespace {

// By the hour on this PC's clock.
const char* Greeting(size_t pick) {
    const std::string hour_text = LocalTime(static_cast<int64_t>(std::time(nullptr)), "%H");
    const int hour = std::atoi(hour_text.c_str());
    static constexpr std::array<std::array<const char*, 3>, 4> kGreetings = {{
        {"Good morning. What are we playing?", "Good morning. One screen or two today?", "Morning. Got a cartridge for me?"},
        {"Good afternoon. Where to today?", "Good afternoon. Ready when you are.", "Afternoon. One screen or two?"},
        {"Good evening. What are we playing?", "Good evening. Got a cartridge for me?", "Evening. Ready when you are."},
        {"Still up? Just one more level.", "A quiet hour for a good game.", "Late one tonight. Where to?"},
    }};
    const auto& now = kGreetings[hour >= 5 && hour < 12 ? 0u : hour >= 12 && hour < 18 ? 1u : hour >= 18 && hour < 23 ? 2u : 3u];
    return now[pick % now.size()];
}

// Sparkles and two cartridges on either side of the logo, `middle` being its centre.
void DrawStartDecorations(ImDrawList* draw, ImVec2 middle, float em, float pixel, const StartColors& colors) {
    const auto put = [&](const PixelArt& art, float x, float y, float size, const ImVec4& main, const ImVec4& second) {
        DrawPixels(draw, art, ImVec2(middle.x + x * em - 0.5f * size * PixelWidth(art), middle.y + y * em - 0.5f * size * PixelHeight(art)),
            size, main, second);
    };
    put(kGbaCartridge, -8.6f, 0.5f, 2.0f * pixel, colors.lavender, colors.rose);
    put(kDsCard, 8.6f, 0.4f, 2.0f * pixel, colors.cyan, colors.lavender);
    put(kSparkle, -5.4f, -1.4f, pixel, colors.cyan, colors.cyan);
    put(kSmallSparkle, -11.4f, -1.3f, pixel, colors.rose, colors.rose);
    put(kSmallSparkle, -5.9f, 2.2f, pixel, colors.rose, colors.rose);
    put(kSparkle, 5.6f, 1.9f, pixel, colors.rose, colors.rose);
    put(kSmallSparkle, 5.3f, -1.7f, pixel, colors.lavender, colors.lavender);
    put(kSparkle, 11.2f, -1.2f, pixel, colors.lavender, colors.lavender);
}

float RecentRowHeight() { return 1.7f * ImGui::GetFontSize(); }

} // namespace

// Everything here is sized from the font and the window. It stands still, so an idle window draws nothing.
void App::DrawStartPage() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const StartColors colors = GetStartColors(light_);
    const float top = static_cast<float>(fullscreen_ ? 0 : menu_height_);
    const ImVec2 origin(viewport->Pos.x, viewport->Pos.y + top);
    const ImVec2 area(viewport->Size.x, viewport->Size.y - top - static_cast<float>(StatusBarHeight()));
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(origin);
    ImGui::SetNextWindowSize(area);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("##start", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);

    const ImVec2 spacing = ImGui::GetStyle().ItemSpacing;
    const float width = std::min(36.0f * em, area.x - 2.0f * em);
    if (recents_stale_) {
        RefreshRecents();
    }
    const int count = static_cast<int>(recents_.size());
    const float row = RecentRowHeight() + spacing.y;
    const int rows = width >= 26.0f * em ? (count + 1) / 2 : count;
    const float list = count > 0 ? 2.0f * em + static_cast<float>(rows) * row : 0.0f;
    const float title = title_font_ ? title_font_->FontSize : em;
    const float rest = title + 5.6f * em + 5.0f * spacing.y; // the name, greeting, button and hint
    // The logo gives way first when the window is small.
    const float logo = logo_ != 0u ? std::clamp(area.y - rest - list - 2.0f * em, 2.8f * em, 6.5f * em) : 0.0f;
    const float height = logo + rest + list;
    const float y = std::max(0.4f * em, (area.y - height) * 0.42f);

    if (area.x > 30.0f * em) {
        const float pixel = std::max(1.0f, std::floor(em / 8.0f));
        const ImVec2 middle(origin.x + area.x * 0.5f, origin.y + y + logo * 0.5f);
        DrawStartDecorations(ImGui::GetWindowDrawList(), middle, em, pixel, colors);
    }

    ImGui::SetCursorPos(ImVec2((area.x - width) * 0.5f, y));
    // The rest of the area, so a long list scrolls in a small window.
    ImGui::BeginChild("##start_content", ImVec2(width, 0.0f), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoBackground);
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow)) {
        ImGui::SetWindowFocus(); // so that Tab and the arrow keys start here
    }
    const auto centered = [width](float item) { ImGui::SetCursorPosX(std::max(0.0f, (width - item) * 0.5f)); };
    if (logo_ != 0u) {
        centered(logo);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Image(static_cast<ImTextureID>(static_cast<intptr_t>(logo_)), ImVec2(logo, logo));
        const bool hovered = ImGui::IsItemHovered();
        if (hovered && !logo_hovered_ && AnimationsEnabled()) {
            sparkle_time_ = Clock::now();
        }
        logo_hovered_ = hovered;
        DrawSparkles(ImVec2(at.x + logo * 0.5f, at.y + logo * 0.5f), logo);
    }
    ImGui::PushFont(title_font_);
    centered(ImGui::CalcTextSize("emuGBDS").x);
    ImGui::TextUnformatted("emuGBDS");
    ImGui::PopFont();
    const char* greeting = Greeting(greeting_);
    centered(ImGui::CalcTextSize(greeting).x);
    ImGui::TextDisabled("%s", greeting);
    ImGui::Dummy(ImVec2(0.0f, 0.2f * em));

    const ImVec2 button(11.0f * em, 2.1f * em);
    centered(button.x);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.4f * em);
    ImGui::PushStyleColor(ImGuiCol_Text, colors.on_button);
    ImGui::PushStyleColor(ImGuiCol_Button, colors.button);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.button_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.button_hover);
    if (ImGui::Button("Open ROM...", button)) {
        BrowseForRom();
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();

    const bool dragging = FileDragOver();
    const char* hint = dragging ? "Let go to play" : "or drop a .gb, .gbc, .gba or .nds file here";
    centered(ImGui::CalcTextSize(hint).x);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(dragging ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    ImGui::TextUnformatted(hint);
    ImGui::PopStyleColor();
    if (count > 0) {
        DrawRecentGames(width);
    }
    ImGui::EndChild();
    // The version, where there is room for it.
    const char* version = "v" EMUGBDS_VERSION;
    const ImVec2 version_size = ImGui::CalcTextSize(version);
    if (y + height + version_size.y * 2.0f < area.y) {
        ImGui::GetWindowDrawList()->AddText(ImVec2(origin.x + area.x - version_size.x - 0.6f * em, origin.y + area.y - version_size.y - 0.4f * em),
            ImGui::GetColorU32(ImGuiCol_TextDisabled), version);
    }
    if (dragging) {
        const float inset = 0.5f * em;
        ImGui::GetForegroundDrawList(ImGui::GetMainViewport())->AddRect(ImVec2(origin.x + inset, origin.y + inset),
            ImVec2(origin.x + area.x - inset, origin.y + area.y - inset), ImGui::GetColorU32(colors.cyan), 0.5f * em, 0, 3.0f);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}


// The pointer reaching the logo sets off one short twinkle, inside the time the window is awake anyway.
void App::DrawSparkles(const ImVec2& middle, float size) {
    constexpr double kSeconds = 0.6;
    const double age = SecondsSince(sparkle_time_);
    if (age >= kSeconds) {
        return;
    }
    const StartColors colors = GetStartColors(light_);
    const float swell = static_cast<float>(std::sin(age / kSeconds * 3.14159265));
    static constexpr std::array<ImVec2, 5> kPlaces = {{{-0.55f, -0.38f}, {0.5f, -0.5f}, {0.62f, 0.2f}, {-0.6f, 0.3f}, {0.05f, -0.66f}}};
    for (size_t i = 0; i < kPlaces.size(); ++i) {
        ImVec4 color = i % 3u == 0u ? colors.cyan : i % 3u == 1u ? colors.rose : colors.lavender;
        color.w = swell;
        const float pixel = std::max(1.0f, std::floor(size / 48.0f));
        DrawPixels(ImGui::GetWindowDrawList(), i % 2u == 0u ? kSparkle : kSmallSparkle,
            ImVec2(middle.x + kPlaces[i].x * size, middle.y + kPlaces[i].y * size - swell * 2.0f * pixel), pixel, color, color);
    }
    awake_until_ = std::max(awake_until_, sparkle_time_ + std::chrono::milliseconds(650));
}


// Pinned games first, then the latest. Whether the files are still there is only looked at now and then.
void App::RefreshRecents() {
    recents_stale_ = false;
    recents_.clear();
    for (const std::string& rom : settings_.recent_roms) {
        std::error_code error;
        recents_.push_back({rom, !std::filesystem::is_regular_file(std::filesystem::u8path(rom), error)});
    }
    std::stable_partition(recents_.begin(), recents_.end(),
        [this](const RecentGame& game) { return settings_.pinned_roms.count(game.rom) != 0u; });
}


void App::DrawRecentGames(float width) {
    const StartColors colors = GetStartColors(light_);
    const float em = ImGui::GetFontSize();
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float row = RecentRowHeight();
    std::string pick;
    ImGui::Dummy(ImVec2(0.0f, 0.2f * em));
    ImGui::TextUnformatted("Recent games");
    const int columns = width >= 26.0f * em ? 2 : 1;
    const float bar = ImGui::GetScrollMaxY() > 0.0f ? ImGui::GetStyle().ScrollbarSize : 0.0f;
    const float cell = (width - bar - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns);
    int index = 0;
    for (const RecentGame& game : recents_) {
        if (index++ % columns != 0) {
            ImGui::SameLine();
        }
        const std::filesystem::path path = std::filesystem::u8path(game.rom);
        const bool ds = Lower(path.extension().u8string()) == ".nds";
        const bool pinned = settings_.pinned_roms.count(game.rom) != 0u;
        const ImVec2 corner = ImGui::GetCursorScreenPos();
        const std::string name = path.stem().u8string();
        ImGui::PushID(game.rom.c_str());
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4()); // a button cannot keep its text clear of the pictures: drawn below
        if (ImGui::Button(name.c_str(), ImVec2(cell, row))) {
            pick = game.rom;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemFocused() && (ImGui::IsKeyPressed(ImGuiKey_Menu, false) || ImGui::IsKeyChordPressed(ImGuiMod_Shift | ImGuiKey_F10))) {
            ImGui::OpenPopup("##recent");
        }
        ImGui::OpenPopupOnItemClick("##recent", ImGuiPopupFlags_MouseButtonRight);
        const auto played = settings_.playtime.find(game.rom);
        std::string about = game.missing ? "This file is not there right now.\n" + game.rom : game.rom;
        about += played != settings_.playtime.end() && played->second >= 60 ? "\nPlayed " + PlaytimeText(played->second) : "";
        ImGui::SetItemTooltip("%s\nRight-click for more", about.c_str());
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(12.0f), Px(10.0f))); // the page itself has none
        if (ImGui::BeginPopup("##recent")) {
            DrawRecentMenu(game);
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
        ImGui::PopID();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float pixel = std::max(1.0f, std::floor(em / 8.0f));
        const PixelArt& art = ds ? kDsCard : kGbaCartridge;
        const ImVec4 grey = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        DrawPixels(draw, art, ImVec2(corner.x + 1.3f * em - 0.5f * pixel * PixelWidth(art), corner.y + 0.5f * (row - pixel * PixelHeight(art))),
            pixel, game.missing ? grey : ds ? colors.cyan : colors.lavender, game.missing ? grey : colors.rose);
        const std::string tag = std::string(pinned ? "Pinned  " : "") + (game.missing ? "Missing" : ds ? "DS" : Lower(path.extension().u8string()) == ".gb" ? "GB" : Lower(path.extension().u8string()) == ".gbc" ? "GBC" : "GBA");
        const ImVec2 size = ImGui::CalcTextSize(tag.c_str());
        const float text_y = corner.y + 0.5f * (row - size.y);
        const float tag_x = corner.x + cell - size.x - 0.5f * em;
        draw->AddText(ImVec2(tag_x, text_y), ImGui::GetColorU32(ImGuiCol_TextDisabled), tag.c_str());
        const ImVec4 clip(corner.x, corner.y, tag_x - 0.5f * em, corner.y + row);
        draw->AddText(nullptr, 0.0f, ImVec2(corner.x + 2.6f * em, text_y),
            ImGui::GetColorU32(game.missing ? ImGuiCol_TextDisabled : ImGuiCol_Text), name.c_str(), nullptr, 0.0f, &clip);
    }
    if (!pick.empty()) {
        OpenRom(std::filesystem::u8path(pick)); // changes the list, so only after the loop
    }
}


void App::DrawRecentMenu(const RecentGame& game) {
    const std::filesystem::path path = std::filesystem::u8path(game.rom);
    const bool pinned = settings_.pinned_roms.count(game.rom) != 0u;
    if (ImGui::MenuItem(pinned ? "Unpin" : "Pin to the top")) {
        if (pinned) {
            settings_.pinned_roms.erase(game.rom);
        } else {
            settings_.pinned_roms.insert(game.rom);
        }
        recents_stale_ = true; // drawn anew next frame
        SaveSettings();
    }
    if (ImGui::MenuItem("Save backups...")) {
        OpenVault(path);
    }
    if (ImGui::MenuItem("Put into the DS...", nullptr, false, !game.missing && (Lower(path.extension().u8string()) == ".nds" || Lower(path.extension().u8string()) == ".gba"))) {
        SetSlot(Lower(path.extension().u8string()) == ".nds" ? 1 : 2, path);
        OpenCarts();
    }
    ImGui::SetItemTooltip("To play with a DS card and a GBA cartridge together");
    if (ImGui::MenuItem("Show in folder", nullptr, false, !game.missing) && !ShowInFolder(path)) {
        ShowError("Could not open the folder of " + game.rom);
    }
    if (ImGui::MenuItem("Properties...", nullptr, false, !game.missing)) {
        OpenProperties(path);
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Remove from this list")) {
        settings_.RemoveRecentRom(game.rom); // the game, its save and its settings stay
        recents_stale_ = true;
        SaveSettings();
    }
}

} // namespace emugbds::frontend
