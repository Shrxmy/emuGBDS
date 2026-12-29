#include "Theme.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace emugbds::frontend {

ImVec4 Rgb(uint32_t rgb, float alpha) {
    return ImVec4(static_cast<float>((rgb >> 16u) & 0xFFu) / 255.0f, static_cast<float>((rgb >> 8u) & 0xFFu) / 255.0f,
        static_cast<float>(rgb & 0xFFu) / 255.0f, alpha);
}


namespace {
float g_scale = 1.0f;
bool g_light = false;
} // namespace

float Px(float at_100_percent) { return std::floor(at_100_percent * g_scale); }

ImVec4 ErrorColor() { return Rgb(g_light ? 0xB3261Eu : 0xFF9A8Du); }


void ApplyTheme(bool light, float scale) {
    g_scale = scale;
    g_light = light;
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    style.WindowPadding = ImVec2(12.0f, 10.0f);
    style.FramePadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.FrameRounding = 3.0f;
    style.GrabRounding = 3.0f;
    style.ScrollbarRounding = 3.0f;
    style.SeparatorTextBorderSize = 1.0f;
    light ? ImGui::StyleColorsLight(&style) : ImGui::StyleColorsDark(&style);

    const uint32_t accent = light ? 0x6A50C4u : 0x9C86EAu; // the violet of the crystal
    const ImVec4 text = Rgb(light ? 0x1B1D21u : 0xE8E9EBu);
    const ImVec4 window = Rgb(light ? 0xF7F8F9u : 0x1D1E21u);
    const ImVec4 bar = Rgb(light ? 0xE9EBEEu : 0x27292Du);
    const ImVec4 frame = Rgb(light ? 0xE1E4E8u : 0x32353Au);
    const ImVec4 hover = Rgb(light ? 0xD2D7DEu : 0x3F434Au);
    const ImVec4 border = Rgb(light ? 0xC4C9D1u : 0x3A3D43u);
    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text] = text;
    colors[ImGuiCol_TextDisabled] = Rgb(light ? 0x5A606Au : 0xA2A6ADu);
    colors[ImGuiCol_WindowBg] = window;
    colors[ImGuiCol_ChildBg] = Rgb(0u, 0.0f);
    colors[ImGuiCol_PopupBg] = light ? Rgb(0xFFFFFFu) : bar;
    colors[ImGuiCol_Border] = border;
    colors[ImGuiCol_Separator] = border;
    colors[ImGuiCol_MenuBarBg] = bar;
    colors[ImGuiCol_TitleBg] = bar;
    colors[ImGuiCol_TitleBgActive] = bar;
    colors[ImGuiCol_TitleBgCollapsed] = bar;
    colors[ImGuiCol_TableHeaderBg] = bar;
    colors[ImGuiCol_FrameBg] = frame;
    colors[ImGuiCol_FrameBgHovered] = hover;
    colors[ImGuiCol_FrameBgActive] = hover;
    colors[ImGuiCol_Button] = frame;
    colors[ImGuiCol_ButtonHovered] = hover;
    colors[ImGuiCol_ButtonActive] = Rgb(accent, 0.45f);
    colors[ImGuiCol_Header] = Rgb(accent, light ? 0.22f : 0.35f);
    colors[ImGuiCol_HeaderHovered] = Rgb(accent, light ? 0.14f : 0.24f);
    colors[ImGuiCol_HeaderActive] = Rgb(accent, 0.45f);
    colors[ImGuiCol_CheckMark] = Rgb(accent);
    colors[ImGuiCol_SliderGrab] = Rgb(accent);
    colors[ImGuiCol_PlotHistogram] = Rgb(accent, 0.45f); // a progress bar, with text on it
    colors[ImGuiCol_PlotLines] = Rgb(accent);
    colors[ImGuiCol_PlotLinesHovered] = text;
    colors[ImGuiCol_SliderGrabActive] = Rgb(accent);
    colors[ImGuiCol_NavCursor] = Rgb(accent);
    colors[ImGuiCol_TextSelectedBg] = Rgb(accent, 0.35f);
    colors[ImGuiCol_ResizeGrip] = Rgb(0u, 0.0f);
    colors[ImGuiCol_ResizeGripHovered] = Rgb(accent, 0.5f);
    colors[ImGuiCol_ResizeGripActive] = Rgb(accent);
    style.ScaleAllSizes(scale);
}


bool PrimaryButton(const char* label) {
    ImGui::PushStyleColor(ImGuiCol_Text, Rgb(0xFFFFFFu));
    ImGui::PushStyleColor(ImGuiCol_Button, Rgb(0x6A50C4u));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Rgb(0x5A41B0u));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Rgb(0x4C3699u));
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleColor(4);
    return clicked;
}


bool CancelButton(const char* label) {
    const bool clicked = ImGui::Button(label);
    ImGui::SetItemDefaultFocus();
    // The Esc that opened a question must not answer it as well.
    return clicked || (!ImGui::IsWindowAppearing() && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
}


StartColors GetStartColors(bool light) {
    return light ? StartColors{Rgb(0x9A83DCu), Rgb(0x45A9BFu), Rgb(0xD9779Au), Rgb(0x6A50C4u), Rgb(0x5A41B0u), Rgb(0xFFFFFFu)}
                 : StartColors{Rgb(0xB9A7F0u), Rgb(0x8FDDEBu), Rgb(0xF2A9C4u), Rgb(0xC3B4F5u), Rgb(0xD3C8FAu), Rgb(0x221A3Du)};
}


float PixelWidth(const PixelArt& art) { return static_cast<float>(std::char_traits<char>::length(art[0])); }

float PixelHeight(const PixelArt& art) {
    return static_cast<float>(std::count_if(art.begin(), art.end(), [](const char* line) { return line != nullptr; }));
}

void DrawPixels(ImDrawList* draw, const PixelArt& art, ImVec2 at, float pixel, const ImVec4& main, const ImVec4& second) {
    at = ImVec2(std::floor(at.x), std::floor(at.y));
    for (size_t y = 0u; y < art.size() && art[y] != nullptr; ++y) {
        for (size_t x = 0u; art[y][x] != '\0';) {
            size_t end = x + 1u;
            while (art[y][end] == art[y][x]) {
                ++end; // one rectangle for a run of the same colour
            }
            if (art[y][x] != ' ') {
                const ImVec2 min(at.x + static_cast<float>(x) * pixel, at.y + static_cast<float>(y) * pixel);
                draw->AddRectFilled(min, ImVec2(at.x + static_cast<float>(end) * pixel, min.y + pixel),
                    ImGui::ColorConvertFloat4ToU32(art[y][x] == '#' ? main : second));
            }
            x = end;
        }
    }
}

} // namespace emugbds::frontend
