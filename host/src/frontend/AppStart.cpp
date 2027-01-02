#include "AppWindow.h"
#include "TexturePack.h"

#include "emugbds/nds/NdsCartridgeHeader.h"

#include <cmath>
#include <fstream>

namespace emugbds::frontend {
namespace {

// Quiet 4-generation cartridge lineup below the icon: GB, GBC, GBA, DS in deeper muted flat style.
void DrawPlatformLineup(float width, float em, bool light) {
    static constexpr std::array<CartridgeKind, 4> kOrder = {
        CartridgeKind::Gb, CartridgeKind::Gbc, CartridgeKind::Gba, CartridgeKind::Ds,
    };
    const float slot_gap = 4.2f * em;
    const float row_w = slot_gap * static_cast<float>(kOrder.size());
    const float cart_h = 1.45f * em;
    const float label_h = em;
    const float block_h = cart_h + 0.35f * em + label_h;
    ImGui::SetCursorPosX(std::max(0.0f, (width - row_w) * 0.5f));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(row_w, block_h));

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 label_col = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const float base_y = origin.y + cart_h;
    for (size_t i = 0; i < kOrder.size(); ++i) {
        const CartridgeKind kind = kOrder[i];
        const float cx = origin.x + (static_cast<float>(i) + 0.5f) * slot_gap;
        // Scale GBA slightly shorter so its wider landscape shell matches the visual weight of upright carts.
        const float h = kind == CartridgeKind::Gba ? cart_h * 0.80f : cart_h;
        DrawCartridgeIcon(draw, kind, ImVec2(cx, base_y - 0.5f * h), h, light);
        const char* label = CartridgeLabel(kind);
        const ImVec2 text_size = ImGui::CalcTextSize(label);
        draw->AddText(ImVec2(std::floor(cx - 0.5f * text_size.x), std::floor(base_y + 0.25f * em)), label_col, label);
    }
}

float RecentRowHeight() { return 1.7f * ImGui::GetFontSize(); }

// Reads the short ROM header tag (GB/GBC title or GBA/DS 4-char game code) and picks an iconic
// real-world cartridge shell color for well-known GB/GBC/GBA carts.
void InspectCartIdentity(const std::filesystem::path& path, CartridgeKind kind, std::string& code_out, uint32_t& shell_rgb) {
    code_out.clear();
    shell_rgb = 0u;
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    if (kind == CartridgeKind::Gb || kind == CartridgeKind::Gbc) {
        std::array<char, 0x150> head{};
        if (!in.read(head.data(), static_cast<std::streamsize>(head.size()))) return;
        std::string title;
        for (size_t i = 0x134u; i < 0x143u && head[i] != '\0'; ++i) {
            const unsigned char c = static_cast<unsigned char>(head[i]);
            if (c >= 0x20u && c < 0x7Fu) title.push_back(static_cast<char>(c));
        }
        while (!title.empty() && title.back() == ' ') title.pop_back();
        code_out = title;
        const std::string up = Lower(title);
        if (up.find("pokemon red") != std::string::npos) shell_rgb = 0xC83A3Au;
        else if (up.find("pokemon blue") != std::string::npos) shell_rgb = 0x3B6FD4u;
        else if (up.find("pokemon yell") != std::string::npos) shell_rgb = 0xE2BD36u;
        else if (up.find("pokemon_gl") != std::string::npos || up.find("pokemon gold") != std::string::npos) shell_rgb = 0xC9A03Cu;
        else if (up.find("pokemon_sl") != std::string::npos || up.find("pokemon silv") != std::string::npos) shell_rgb = 0x9FA8B8u;
        else if (up.find("pm_crystal") != std::string::npos || up.find("crystal") != std::string::npos) shell_rgb = 0x5EB8D8u;
        else if (up.find("pokepinball") != std::string::npos || up.find("pokemon tcg") != std::string::npos || up.find("puzzle") != std::string::npos) shell_rgb = 0x3E434Fu;
        else if (up.find("donkey kong") != std::string::npos) shell_rgb = 0xDFC138u;
    } else if (kind == CartridgeKind::Gba || kind == CartridgeKind::Ds) {
        std::array<char, 0xB0> head{};
        if (!in.read(head.data(), static_cast<std::streamsize>(head.size()))) return;
        const size_t off = kind == CartridgeKind::Gba ? 0xACu : 0x0Cu;
        std::string code;
        for (size_t i = 0u; i < 4u; ++i) {
            const unsigned char c = static_cast<unsigned char>(head[off + i]);
            if (std::isalnum(c)) code.push_back(static_cast<char>(c));
        }
        code_out = code;
        if (kind == CartridgeKind::Gba && code.size() >= 3u) {
            const std::string p = code.substr(0, 3);
            if (p == "AXV") shell_rgb = 0xB82838u;      // Ruby
            else if (p == "AXP") shell_rgb = 0x2C54B8u; // Sapphire
            else if (p == "BPE") shell_rgb = 0x2A9E62u; // Emerald
            else if (p == "BPR") shell_rgb = 0xD84828u; // FireRed
            else if (p == "BPG") shell_rgb = 0x44A848u; // LeafGreen
            else if (p[0] == 'U') shell_rgb = 0x6C665Au; // Boktai solar cart
            else if (p == "RZW" || p == "KYG") shell_rgb = 0x484C5Cu; // Gyro cart
            else if (p == "V49") shell_rgb = 0x5A5448u; // Drill Dozer rumble cart
        }
    }
}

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
    const float list = count > 0 ? 0.6f * em + ImGui::GetFrameHeight() + spacing.y + static_cast<float>(rows) * row : 0.0f;
    const bool show_lineup = area.x >= 20.0f * em && area.y >= 19.0f * em;
    const float lineup_h = show_lineup ? 3.2f * em + spacing.y : 0.0f;
    const float rest = 4.0f * em + 3.0f * spacing.y; // Open ROM button and drop hint
    // The logo gives way first when the window is small.
    const float logo = logo_ != 0u ? std::clamp(area.y - lineup_h - rest - list - 2.0f * em, 2.4f * em, 5.6f * em) : 0.0f;
    const float height = logo + lineup_h + rest + list;
    const float y = std::max(0.4f * em, (area.y - height) * 0.42f);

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
    if (show_lineup) {
        ImGui::Dummy(ImVec2(0.0f, 0.35f * em));
        DrawPlatformLineup(width, em, light_);
        ImGui::Dummy(ImVec2(0.0f, 0.45f * em));
    } else {
        ImGui::Dummy(ImVec2(0.0f, 0.35f * em));
    }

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


// Subtle vector twinkle when the pointer reaches the logo, inside the time the window is awake anyway.
void App::DrawSparkles(const ImVec2& middle, float size) {
    constexpr double kSeconds = 0.6;
    const double age = SecondsSince(sparkle_time_);
    if (age >= kSeconds) {
        return;
    }
    const StartColors colors = GetStartColors(light_);
    const float swell = static_cast<float>(std::sin(age / kSeconds * 3.14159265));
    static constexpr std::array<ImVec2, 3> kPlaces = {{{-0.52f, -0.34f}, {0.50f, -0.44f}, {0.56f, 0.24f}}};
    for (size_t i = 0; i < kPlaces.size(); ++i) {
        ImVec4 color = i == 0u ? colors.cyan : i == 1u ? colors.rose : colors.lavender;
        color.w = swell * 0.85f;
        const float radius = std::max(2.5f, size * (i == 1u ? 0.055f : 0.07f));
        DrawCrystalDiamond(ImGui::GetWindowDrawList(),
            ImVec2(middle.x + kPlaces[i].x * size, middle.y + kPlaces[i].y * size - swell * 2.5f), radius, color);
    }
    awake_until_ = std::max(awake_until_, sparkle_time_ + std::chrono::milliseconds(650));
}


// Pinned games first, then the latest. Whether the files are still there is only looked at now and then.
void App::RefreshRecents() {
    recents_stale_ = false;
    for (RecentGame& game : recents_) {
        DeleteUiTexture(game.icon);
    }
    recents_.clear();
    std::array<uint32_t, 32 * 32> icon;
    const std::filesystem::path icons_dir = BasePath() / "icons";
    const auto try_custom_icon = [&](const std::string& stem) -> ImTextureID {
        if (stem.empty()) return 0u;
        for (const char* ext : {".png", ".bmp"}) {
            uint32_t w = 0u, h = 0u;
            std::vector<uint8_t> rgba;
            if (LoadCustomIcon(icons_dir / std::filesystem::u8path(stem + ext), w, h, rgba)) {
                return CreateUiTexture(w, h, rgba.data());
            }
        }
        return 0u;
    };
    for (const std::string& rom : settings_.recent_roms) {
        const std::filesystem::path path = std::filesystem::u8path(rom);
        std::error_code error;
        RecentGame game{rom, !std::filesystem::is_regular_file(path, error)};
        if (!game.missing) {
            const CartridgeKind kind = CartridgeKindForExtension(path.extension().u8string());
            std::string code;
            InspectCartIdentity(path, kind, code, game.shell_rgb);
            // Check icons/<rom-name>.png|.bmp first, then icons/<game-code>.png|.bmp, then DS banner.
            game.icon = try_custom_icon(path.stem().u8string());
            if (game.icon == 0u) game.icon = try_custom_icon(code);
            if (game.icon == 0u && kind == CartridgeKind::Ds && nds::ReadNdsBannerIcon(path, icon)) {
                game.icon = CreateUiTexture(32u, 32u, icon.data());
            }
        }
        recents_.push_back(std::move(game));
    }
    std::stable_partition(recents_.begin(), recents_.end(),
        [this](const RecentGame& game) { return settings_.pinned_roms.count(game.rom) != 0u; });
}


void App::DrawRecentGames(float width) {
    const float em = ImGui::GetFontSize();
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float row = RecentRowHeight();
    std::string pick;
    ImGui::Dummy(ImVec2(0.0f, 0.2f * em));
    const int columns = width >= 26.0f * em ? 2 : 1;
    const float bar = ImGui::GetScrollMaxY() > 0.0f ? ImGui::GetStyle().ScrollbarSize : 0.0f;
    // One row for heading, systems and search. The heading gives way first, then the search.
    if (width >= 34.0f * em) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Recent games");
        ImGui::SameLine(0.0f, em);
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.5f * em, ImGui::GetStyle().FramePadding.y));
    const auto pill = [this, em](const char* label, std::optional<CartridgeKind> system) {
        const bool active = start_system_ == system;
        ImGui::PushStyleColor(ImGuiCol_Button, active ? ImGui::GetStyleColorVec4(ImGuiCol_Header) : ImVec4());
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(active ? ImGuiCol_Text : ImGuiCol_TextDisabled));
        if (ImGui::Button(label)) {
            start_system_ = system;
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine(0.0f, 0.2f * em);
    };
    pill("All", std::nullopt);
    for (const CartridgeKind kind : {CartridgeKind::Ds, CartridgeKind::Gba, CartridgeKind::Gbc, CartridgeKind::Gb}) {
        pill(CartridgeLabel(kind), kind);
    }
    ImGui::PopStyleVar();
    std::string wanted;
    if (ImGui::GetMainViewport()->Size.x >= Px(420.0f)) {
        const float search = std::min(12.0f * em, width - bar - ImGui::GetCursorPosX() - gap);
        ImGui::SetCursorPosX(width - bar - search);
        ImGui::SetNextItemWidth(search);
        ImGui::InputTextWithHint("##filter", "Filter games...", start_filter_.data(), start_filter_.size());
        wanted = Lower(start_filter_.data()); // out of sight, it does not filter
    } else {
        ImGui::NewLine();
    }
    const float cell = (width - bar - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns);
    int index = 0;
    for (const RecentGame& game : recents_) {
        const std::filesystem::path path = std::filesystem::u8path(game.rom);
        const CartridgeKind kind = CartridgeKindForExtension(path.extension().u8string());
        const std::string name = path.stem().u8string();
        if ((start_system_ && kind != *start_system_) || Lower(name).find(wanted) == std::string::npos) {
            continue;
        }
        if (index++ % columns != 0) {
            ImGui::SameLine();
        }
        const bool pinned = settings_.pinned_roms.count(game.rom) != 0u;
        const ImVec2 corner = ImGui::GetCursorScreenPos();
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
        const ImVec2 middle(corner.x + 1.25f * em, corner.y + 0.5f * row);
        if (game.icon != 0u) {
            const float half = 0.7f * em;
            draw->AddImage(game.icon, ImVec2(middle.x - half, middle.y - half), ImVec2(middle.x + half, middle.y + half));
        } else {
            DrawCartridgeIcon(draw, kind, middle, kind == CartridgeKind::Gba ? 0.88f * em : 1.08f * em, light_, game.missing, game.shell_rgb);
        }
        const std::string tag = std::string(pinned ? "Pinned  " : "") + (game.missing ? "Missing" : CartridgeLabel(kind));
        const ImVec2 size = ImGui::CalcTextSize(tag.c_str());
        const float text_y = corner.y + 0.5f * (row - size.y);
        const float tag_x = corner.x + cell - size.x - 0.5f * em;
        draw->AddText(ImVec2(tag_x, text_y), ImGui::GetColorU32(ImGuiCol_TextDisabled), tag.c_str());
        const ImVec4 clip(corner.x, corner.y, tag_x - 0.5f * em, corner.y + row);
        draw->AddText(nullptr, 0.0f, ImVec2(corner.x + 2.6f * em, text_y),
            ImGui::GetColorU32(game.missing ? ImGuiCol_TextDisabled : ImGuiCol_Text), name.c_str(), nullptr, 0.0f, &clip);
    }
    if (index == 0) {
        ImGui::TextDisabled("No games match.");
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
