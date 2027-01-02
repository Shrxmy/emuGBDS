#include "Theme.h"

#include <algorithm>
#include <array>
#include <cctype>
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
    style.FramePadding = ImVec2(9.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 5.0f);
    style.IndentSpacing = 18.0f;
    style.ScrollbarSize = 11.0f;
    style.GrabMinSize = 10.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.ChildRounding = 6.0f;
    style.PopupRounding = 6.0f;
    style.FrameRounding = 6.0f;
    style.GrabRounding = 6.0f;
    style.ScrollbarRounding = 6.0f;
    style.TabRounding = 5.0f;
    style.SeparatorTextBorderSize = 1.0f;
    style.SeparatorTextPadding = ImVec2(14.0f, 4.0f);
    style.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    light ? ImGui::StyleColorsLight(&style) : ImGui::StyleColorsDark(&style);

    const uint32_t accent = light ? 0x6A50C4u : 0x9C86EAu; // the violet of the crystal
    const ImVec4 text = Rgb(light ? 0x1B1D21u : 0xEAECEF);
    const ImVec4 window = Rgb(light ? 0xF6F7F9u : 0x18191Cu);
    const ImVec4 child = Rgb(light ? 0xFFFFFFu : 0x1E2024u);
    const ImVec4 bar = Rgb(light ? 0xECEEF2u : 0x202226u);
    const ImVec4 frame = Rgb(light ? 0xE5E8EEu : 0x2A2D33u);
    const ImVec4 hover = Rgb(light ? 0xD8DDE6u : 0x363A42u);
    const ImVec4 border = Rgb(light ? 0xD4D9E1u : 0x2E3138u);
    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text] = text;
    colors[ImGuiCol_TextDisabled] = Rgb(light ? 0x5E6570u : 0x989DA6u);
    colors[ImGuiCol_WindowBg] = window;
    colors[ImGuiCol_ChildBg] = Rgb(0u, 0.0f);
    colors[ImGuiCol_PopupBg] = light ? Rgb(0xFFFFFFu) : Rgb(0x23252Au);
    colors[ImGuiCol_Border] = border;
    colors[ImGuiCol_Separator] = border;
    colors[ImGuiCol_MenuBarBg] = bar;
    colors[ImGuiCol_TitleBg] = bar;
    colors[ImGuiCol_TitleBgActive] = bar;
    colors[ImGuiCol_TitleBgCollapsed] = bar;
    colors[ImGuiCol_TableHeaderBg] = bar;
    colors[ImGuiCol_TableRowBgAlt] = light ? Rgb(0x000000u, 0.025f) : Rgb(0xFFFFFFu, 0.025f);
    colors[ImGuiCol_FrameBg] = frame;
    colors[ImGuiCol_FrameBgHovered] = hover;
    colors[ImGuiCol_FrameBgActive] = hover;
    colors[ImGuiCol_Button] = frame;
    colors[ImGuiCol_ButtonHovered] = hover;
    colors[ImGuiCol_ButtonActive] = Rgb(accent, 0.45f);
    colors[ImGuiCol_Header] = Rgb(accent, light ? 0.20f : 0.30f);
    colors[ImGuiCol_HeaderHovered] = Rgb(accent, light ? 0.12f : 0.20f);
    colors[ImGuiCol_HeaderActive] = Rgb(accent, 0.42f);
    colors[ImGuiCol_CheckMark] = Rgb(accent);
    colors[ImGuiCol_SliderGrab] = Rgb(accent);
    colors[ImGuiCol_SliderGrabActive] = Rgb(accent);
    colors[ImGuiCol_ScrollbarBg] = Rgb(0u, 0.0f);
    colors[ImGuiCol_ScrollbarGrab] = Rgb(light ? 0xB8BFCBu : 0x454954u, 0.7f);
    colors[ImGuiCol_ScrollbarGrabHovered] = Rgb(light ? 0x9CA4B3u : 0x575C68u, 0.9f);
    colors[ImGuiCol_ScrollbarGrabActive] = Rgb(accent, 0.85f);
    colors[ImGuiCol_PlotHistogram] = Rgb(accent, 0.45f); // a progress bar, with text on it
    colors[ImGuiCol_PlotLines] = Rgb(accent);
    colors[ImGuiCol_PlotLinesHovered] = text;
    colors[ImGuiCol_NavCursor] = Rgb(accent);
    colors[ImGuiCol_TextSelectedBg] = Rgb(accent, 0.35f);
    colors[ImGuiCol_ResizeGrip] = Rgb(0u, 0.0f);
    colors[ImGuiCol_ResizeGripHovered] = Rgb(accent, 0.5f);
    colors[ImGuiCol_ResizeGripActive] = Rgb(accent);
    (void)child;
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


CartridgeKind CartridgeKindForExtension(std::string_view extension) {
    std::string lower;
    lower.reserve(extension.size());
    for (unsigned char ch : extension) {
        lower.push_back(static_cast<char>(std::tolower(ch)));
    }
    if (lower == ".gb") {
        return CartridgeKind::Gb;
    }
    if (lower == ".gbc") {
        return CartridgeKind::Gbc;
    }
    if (lower == ".nds") {
        return CartridgeKind::Ds;
    }
    if (lower == ".dsi") {
        return CartridgeKind::Dsi;
    }
    return CartridgeKind::Gba;
}


const char* CartridgeLabel(CartridgeKind kind) {
    switch (kind) {
        case CartridgeKind::Gb: return "GB";
        case CartridgeKind::Gbc: return "GBC";
        case CartridgeKind::Gba: return "GBA";
        case CartridgeKind::Ds: return "DS";
        case CartridgeKind::Dsi: return "DSi";
    }
    return "GBA";
}


float CartridgeAspect(CartridgeKind kind) {
    switch (kind) {
        case CartridgeKind::Gb: return 0.86f;
        case CartridgeKind::Gbc: return 0.86f;
        case CartridgeKind::Gba: return 1.46f;
        case CartridgeKind::Ds: return 0.94f;
        case CartridgeKind::Dsi: return 0.94f;
    }
    return 1.0f;
}


namespace {

struct CartPalette {
    ImU32 shell;
    ImU32 label;
    ImU32 detail;
};

CartPalette GetCartPalette(CartridgeKind kind, bool light, bool muted) {
    if (muted) {
        if (light) {
            return {
                ImGui::ColorConvertFloat4ToU32(Rgb(0xD2D6DEu)),
                ImGui::ColorConvertFloat4ToU32(Rgb(0xEAEDF2u)),
                ImGui::ColorConvertFloat4ToU32(Rgb(0xB8BDC8u)),
            };
        }
        return {
            ImGui::ColorConvertFloat4ToU32(Rgb(0x4A4E58u)),
            ImGui::ColorConvertFloat4ToU32(Rgb(0x636874u)),
            ImGui::ColorConvertFloat4ToU32(Rgb(0x393C44u)),
        };
    }
    // Deeper, bolder muted tones within the app's clean palette (no outlines, no neon).
    if (light) {
        switch (kind) {
            case CartridgeKind::Gb:  return {ImGui::ColorConvertFloat4ToU32(Rgb(0x6D7586u)), ImGui::ColorConvertFloat4ToU32(Rgb(0xC5CBD7u)), ImGui::ColorConvertFloat4ToU32(Rgb(0x525968u))};
            case CartridgeKind::Gbc: return {ImGui::ColorConvertFloat4ToU32(Rgb(0x7462A6u)), ImGui::ColorConvertFloat4ToU32(Rgb(0xC5BAE3u)), ImGui::ColorConvertFloat4ToU32(Rgb(0x594987u))};
            case CartridgeKind::Gba: return {ImGui::ColorConvertFloat4ToU32(Rgb(0xA16786u)), ImGui::ColorConvertFloat4ToU32(Rgb(0xDBBACCu)), ImGui::ColorConvertFloat4ToU32(Rgb(0x7F4E69u))};
            case CartridgeKind::Ds:  return {ImGui::ColorConvertFloat4ToU32(Rgb(0x4F837Du)), ImGui::ColorConvertFloat4ToU32(Rgb(0xB4D4D0u)), ImGui::ColorConvertFloat4ToU32(Rgb(0x3B6762u))};
            case CartridgeKind::Dsi: return {ImGui::ColorConvertFloat4ToU32(Rgb(0x5778A0u)), ImGui::ColorConvertFloat4ToU32(Rgb(0xB7CCE3u)), ImGui::ColorConvertFloat4ToU32(Rgb(0x415D80u))};
        }
    }
    switch (kind) {
        case CartridgeKind::Gb:  return {ImGui::ColorConvertFloat4ToU32(Rgb(0x666E80u)), ImGui::ColorConvertFloat4ToU32(Rgb(0xA4ACBDu)), ImGui::ColorConvertFloat4ToU32(Rgb(0x4B5261u))};
        case CartridgeKind::Gbc: return {ImGui::ColorConvertFloat4ToU32(Rgb(0x7C6BA9u)), ImGui::ColorConvertFloat4ToU32(Rgb(0xB8ABD9u)), ImGui::ColorConvertFloat4ToU32(Rgb(0x5F5089u))};
        case CartridgeKind::Gba: return {ImGui::ColorConvertFloat4ToU32(Rgb(0xA76F8Du)), ImGui::ColorConvertFloat4ToU32(Rgb(0xD6B0C4u)), ImGui::ColorConvertFloat4ToU32(Rgb(0x84536Eu))};
        case CartridgeKind::Ds:  return {ImGui::ColorConvertFloat4ToU32(Rgb(0x5A8D87u)), ImGui::ColorConvertFloat4ToU32(Rgb(0xA4CCC7u)), ImGui::ColorConvertFloat4ToU32(Rgb(0x426F6Au))};
        case CartridgeKind::Dsi: return {ImGui::ColorConvertFloat4ToU32(Rgb(0x6081A8u)), ImGui::ColorConvertFloat4ToU32(Rgb(0xA7C0DCu)), ImGui::ColorConvertFloat4ToU32(Rgb(0x476487u))};
    }
    return {ImGui::ColorConvertFloat4ToU32(Rgb(0xA76F8Du)), ImGui::ColorConvertFloat4ToU32(Rgb(0xD6B0C4u)), ImGui::ColorConvertFloat4ToU32(Rgb(0x84536Eu))};
}

CartPalette CustomCartPalette(uint32_t rgb) {
    const auto clamp_u8 = [](float v) { return static_cast<uint32_t>(std::clamp(std::lround(v), 0L, 255L)); };
    const float r = static_cast<float>((rgb >> 16u) & 0xFFu);
    const float g = static_cast<float>((rgb >> 8u) & 0xFFu);
    const float b = static_cast<float>(rgb & 0xFFu);
    const uint32_t label = (clamp_u8(r + (255.0f - r) * 0.58f) << 16u) |
                           (clamp_u8(g + (255.0f - g) * 0.58f) << 8u) |
                           clamp_u8(b + (255.0f - b) * 0.58f);
    const uint32_t detail = (clamp_u8(r * 0.72f) << 16u) |
                            (clamp_u8(g * 0.72f) << 8u) |
                            clamp_u8(b * 0.72f);
    return {
        ImGui::ColorConvertFloat4ToU32(Rgb(rgb)),
        ImGui::ColorConvertFloat4ToU32(Rgb(label)),
        ImGui::ColorConvertFloat4ToU32(Rgb(detail)),
    };
}

} // namespace


void DrawCartridgeIcon(ImDrawList* draw, CartridgeKind kind, ImVec2 center, float height, bool light, bool muted,
                       uint32_t shell_rgb) {
    if (draw == nullptr || height < 4.0f) {
        return;
    }
    const CartPalette pal = (!muted && shell_rgb != 0u) ? CustomCartPalette(shell_rgb) : GetCartPalette(kind, light, muted);
    const float w = height * CartridgeAspect(kind);
    const float x0 = std::floor(center.x - 0.5f * w);
    const float y0 = std::floor(center.y - 0.5f * height);
    const float x1 = x0 + std::round(w);
    const float y1 = y0 + std::round(height);
    const float bw = x1 - x0;
    const float bh = y1 - y0;
    const float bar_h = std::max(1.2f, bh * 0.06f);
    const float corner = std::clamp(bh * 0.08f, 1.5f, 3.5f);
    const bool detailed = bh >= 20.0f;

    const auto pt = [&](float nx, float ny) { return ImVec2(x0 + nx * bw, y0 + ny * bh); };

    if (kind == CartridgeKind::Gb) {
        // Tall upright DMG cart: flat pastel shell with top-right notch, soft grip grooves, cream label.
        draw->AddRectFilled(pt(0.06f, 0.04f), pt(0.76f, 0.24f), pal.shell, corner, ImDrawFlags_RoundCornersTop);
        draw->AddRectFilled(pt(0.06f, 0.18f), pt(0.94f, 0.96f), pal.shell, corner, ImDrawFlags_RoundCornersBottom | ImDrawFlags_RoundCornersTopRight);

        draw->AddRectFilled(pt(0.16f, 0.12f), ImVec2(pt(0.66f, 0.12f).x, pt(0.12f, 0.12f).y + bar_h), pal.detail, bar_h * 0.5f);
        if (detailed) {
            draw->AddRectFilled(pt(0.16f, 0.21f), ImVec2(pt(0.66f, 0.21f).x, pt(0.21f, 0.21f).y + bar_h), pal.detail, bar_h * 0.5f);
        }
        draw->AddRectFilled(pt(0.19f, 0.34f), pt(0.81f, 0.77f), pal.label, std::max(1.2f, bh * 0.06f));
        if (detailed) {
            const std::array<ImVec2, 3> arrow = {pt(0.42f, 0.84f), pt(0.58f, 0.84f), pt(0.50f, 0.91f)};
            draw->AddConvexPolyFilled(arrow.data(), 3, pal.detail);
        }
        return;
    }

    if (kind == CartridgeKind::Gbc) {
        // Tall GBC cart: smooth curved top arch, recessed pill emblem, soft rounded label.
        const std::array<ImVec2, 11> body = {
            pt(0.06f, 0.20f),
            pt(0.11f, 0.12f),
            pt(0.21f, 0.06f),
            pt(0.35f, 0.03f),
            pt(0.50f, 0.02f),
            pt(0.65f, 0.03f),
            pt(0.79f, 0.06f),
            pt(0.89f, 0.12f),
            pt(0.94f, 0.20f),
            pt(0.94f, 0.94f),
            pt(0.06f, 0.94f),
        };
        draw->AddConvexPolyFilled(body.data(), static_cast<int>(body.size()), pal.shell);
        draw->AddRectFilled(pt(0.06f, 0.78f), pt(0.94f, 0.96f), pal.shell, corner, ImDrawFlags_RoundCornersBottom);

        const float rx = bw * 0.24f;
        const float ry = std::max(1.4f, bh * 0.055f);
        const ImVec2 oval = pt(0.50f, 0.18f);
        draw->AddRectFilled(ImVec2(oval.x - rx, oval.y - ry), ImVec2(oval.x + rx, oval.y + ry), pal.detail, ry);

        draw->AddRectFilled(pt(0.19f, 0.34f), pt(0.81f, 0.78f), pal.label, std::max(1.6f, bh * 0.08f));
        if (detailed) {
            draw->AddRectFilled(pt(0.30f, 0.86f), ImVec2(pt(0.70f, 0.86f).x, pt(0.86f, 0.86f).y + bar_h), pal.detail, bar_h * 0.5f);
        }
        return;
    }

    if (kind == CartridgeKind::Gba) {
        // Wide low-profile GBA cart: flared top shoulders, soft grip bar, horizontal label.
        const std::array<ImVec2, 6> top_band = {
            pt(0.03f, 0.11f), pt(0.13f, 0.05f), pt(0.87f, 0.05f),
            pt(0.97f, 0.11f), pt(0.97f, 0.33f), pt(0.03f, 0.33f),
        };
        draw->AddConvexPolyFilled(top_band.data(), static_cast<int>(top_band.size()), pal.shell);
        draw->AddRectFilled(pt(0.09f, 0.28f), pt(0.91f, 0.95f), pal.shell, corner, ImDrawFlags_RoundCornersBottom);

        draw->AddRectFilled(pt(0.24f, 0.15f), ImVec2(pt(0.76f, 0.15f).x, pt(0.15f, 0.15f).y + bar_h), pal.detail, bar_h * 0.5f);
        draw->AddRectFilled(pt(0.18f, 0.32f), pt(0.82f, 0.80f), pal.label, std::max(1.3f, bh * 0.07f));
        if (detailed) {
            const std::array<ImVec2, 3> arrow = {pt(0.44f, 0.85f), pt(0.56f, 0.85f), pt(0.50f, 0.91f)};
            draw->AddConvexPolyFilled(arrow.data(), 3, pal.detail);
        }
        return;
    }

    // DS & DSi: compact square Game Card with signature 45-degree bottom-right notch.
    const std::array<ImVec2, 5> body = {
        pt(0.06f, 0.05f),
        pt(0.94f, 0.05f),
        pt(0.94f, 0.75f),
        pt(0.74f, 0.95f),
        pt(0.06f, 0.95f),
    };
    draw->AddConvexPolyFilled(body.data(), static_cast<int>(body.size()), pal.shell);

    draw->AddRectFilled(pt(0.16f, 0.13f), ImVec2(pt(0.84f, 0.13f).x, pt(0.13f, 0.13f).y + bar_h), pal.detail, bar_h * 0.5f);
    draw->AddRectFilled(pt(0.17f, 0.25f), pt(0.83f, 0.76f), pal.label, std::max(1.3f, bh * 0.07f));
    if (kind == CartridgeKind::Dsi) {
        const float r = std::max(2.0f, bh * 0.10f);
        const ImVec2 mark = pt(0.67f, 0.41f);
        const std::array<ImVec2, 4> diamond = {
            ImVec2(mark.x, mark.y - r), ImVec2(mark.x + r * 0.75f, mark.y),
            ImVec2(mark.x, mark.y + r), ImVec2(mark.x - r * 0.75f, mark.y),
        };
        draw->AddConvexPolyFilled(diamond.data(), 4, pal.detail);
    }
    if (detailed) {
        const std::array<ImVec2, 3> arrow = {pt(0.38f, 0.83f), pt(0.50f, 0.83f), pt(0.44f, 0.90f)};
        draw->AddConvexPolyFilled(arrow.data(), 3, pal.detail);
    }
}


void DrawCrystalDiamond(ImDrawList* draw, ImVec2 center, float radius, const ImVec4& color) {
    if (draw == nullptr || radius <= 0.5f || color.w <= 0.01f) {
        return;
    }
    const ImU32 col = ImGui::ColorConvertFloat4ToU32(color);
    const float inner = radius * 0.28f;
    // Two crossed thin diamonds form a clean 4-point star without concave fill.
    const std::array<ImVec2, 4> vert = {
        ImVec2(center.x, center.y - radius), ImVec2(center.x + inner, center.y),
        ImVec2(center.x, center.y + radius), ImVec2(center.x - inner, center.y),
    };
    const std::array<ImVec2, 4> horiz = {
        ImVec2(center.x - radius, center.y), ImVec2(center.x, center.y - inner),
        ImVec2(center.x + radius, center.y), ImVec2(center.x, center.y + inner),
    };
    draw->AddConvexPolyFilled(vert.data(), 4, col);
    draw->AddConvexPolyFilled(horiz.data(), 4, col);
}

} // namespace emugbds::frontend
