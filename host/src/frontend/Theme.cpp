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
    ImU32 stroke;
    ImU32 fill;
    ImU32 label_fill;
    ImU32 detail;
};

CartPalette GetCartPalette(CartridgeKind kind, bool light, bool muted) {
    if (muted) {
        const ImVec4 grey = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        return {
            ImGui::ColorConvertFloat4ToU32(ImVec4(grey.x, grey.y, grey.z, light ? 0.58f : 0.55f)),
            ImGui::ColorConvertFloat4ToU32(ImVec4(grey.x, grey.y, grey.z, light ? 0.14f : 0.12f)),
            ImGui::ColorConvertFloat4ToU32(ImVec4(grey.x, grey.y, grey.z, light ? 0.08f : 0.09f)),
            ImGui::ColorConvertFloat4ToU32(ImVec4(grey.x, grey.y, grey.z, 0.35f)),
        };
    }
    // Soft dusty tones pulled directly from assets/branding/crystalarm-icon.svg (matte fill + calm slate outline, no neon glow).
    if (light) {
        uint32_t line = 0x7A8190u;
        uint32_t shell = 0xD6DAE2u;
        uint32_t label = 0xF2F4F7u;
        switch (kind) {
            case CartridgeKind::Gb:  line = 0x7A8190u; shell = 0xD6DAE2u; label = 0xF2F4F7u; break;
            case CartridgeKind::Gbc: line = 0x787B9Cu; shell = 0xCBC7E2u; label = 0xF3F1F8u; break;
            case CartridgeKind::Gba: line = 0x8D7A89u; shell = 0xDDBACFu; label = 0xF5EDF4u; break;
            case CartridgeKind::Ds:  line = 0x6E8986u; shell = 0xBEDDD4u; label = 0xF1F6F4u; break;
            case CartridgeKind::Dsi: line = 0x6F829Bu; shell = 0xC2D5EAu; label = 0xF2F6FAu; break;
        }
        return {
            ImGui::ColorConvertFloat4ToU32(Rgb(line, 0.78f)),
            ImGui::ColorConvertFloat4ToU32(Rgb(shell, 0.78f)),
            ImGui::ColorConvertFloat4ToU32(Rgb(label, 0.88f)),
            ImGui::ColorConvertFloat4ToU32(Rgb(line, 0.45f)),
        };
    }
    uint32_t line = 0x8D93A0u;
    uint32_t shell = 0x8D93A0u;
    uint32_t label = 0xC8CDD6u;
    switch (kind) {
        case CartridgeKind::Gb:  line = 0x8D93A0u; shell = 0x8D93A0u; label = 0xC8CDD6u; break;
        case CartridgeKind::Gbc: line = 0x958FA8u; shell = 0x9E93B8u; label = 0xCFC7DEu; break;
        case CartridgeKind::Gba: line = 0xA68D9Cu; shell = 0xBD9AB0u; label = 0xDECBD7u; break;
        case CartridgeKind::Ds:  line = 0x85A39Cu; shell = 0x97B9B1u; label = 0xC8DDD8u; break;
        case CartridgeKind::Dsi: line = 0x889BB0u; shell = 0x9BB0C9u; label = 0xCBD7E6u; break;
    }
    return {
        ImGui::ColorConvertFloat4ToU32(Rgb(line, 0.72f)),
        ImGui::ColorConvertFloat4ToU32(Rgb(shell, 0.24f)),
        ImGui::ColorConvertFloat4ToU32(Rgb(label, 0.19f)),
        ImGui::ColorConvertFloat4ToU32(Rgb(line, 0.42f)),
    };
}

} // namespace


void DrawCartridgeIcon(ImDrawList* draw, CartridgeKind kind, ImVec2 center, float height, bool light, bool muted) {
    if (draw == nullptr || height < 4.0f) {
        return;
    }
    const CartPalette pal = GetCartPalette(kind, light, muted);
    const float w = height * CartridgeAspect(kind);
    const float x0 = std::floor(center.x - 0.5f * w) + 0.5f;
    const float y0 = std::floor(center.y - 0.5f * height) + 0.5f;
    const float x1 = x0 + std::round(w);
    const float y1 = y0 + std::round(height);
    const float bw = x1 - x0;
    const float bh = y1 - y0;
    const float stroke = std::clamp(bh * 0.068f, 1.15f, 1.9f);
    const bool detailed = bh >= 20.0f;

    const auto pt = [&](float nx, float ny) { return ImVec2(x0 + nx * bw, y0 + ny * bh); };

    if (kind == CartridgeKind::Gb) {
        // Tall upright DMG cart with top-right power-switch notch and subtle grip lines.
        const std::array<ImVec2, 6> body = {
            pt(0.06f, 0.04f),
            pt(0.76f, 0.04f),
            pt(0.76f, 0.18f),
            pt(0.94f, 0.18f),
            pt(0.94f, 0.96f),
            pt(0.06f, 0.96f),
        };
        // Fill with two non-overlapping rects so we never rely on concave polygon triangulation.
        draw->AddRectFilled(pt(0.06f, 0.04f), pt(0.76f, 0.18f), pal.fill);
        draw->AddRectFilled(pt(0.06f, 0.18f), pt(0.94f, 0.96f), pal.fill);
        draw->AddPolyline(body.data(), static_cast<int>(body.size()), pal.stroke, ImDrawFlags_Closed, stroke);

        // Top grip lines and rectangular label recess.
        draw->AddLine(pt(0.16f, 0.14f), pt(0.66f, 0.14f), pal.detail, std::max(1.0f, stroke * 0.75f));
        if (detailed) {
            draw->AddLine(pt(0.16f, 0.22f), pt(0.66f, 0.22f), pal.detail, std::max(1.0f, stroke * 0.75f));
        }
        const ImVec2 l0 = pt(0.20f, 0.34f);
        const ImVec2 l1 = pt(0.80f, 0.76f);
        const float lr = std::max(1.0f, bh * 0.04f);
        draw->AddRectFilled(l0, l1, pal.label_fill, lr);
        draw->AddRect(l0, l1, pal.detail, lr, 0, std::max(1.0f, stroke * 0.75f));
        if (detailed) {
            const std::array<ImVec2, 3> arrow = {pt(0.43f, 0.84f), pt(0.57f, 0.84f), pt(0.50f, 0.91f)};
            draw->AddConvexPolyFilled(arrow.data(), 3, pal.detail);
        }
        return;
    }

    if (kind == CartridgeKind::Gbc) {
        // Tall GBC cart with the signature curved top arch (no corner notch) and rounded label.
        const std::array<ImVec2, 9> body = {
            pt(0.06f, 0.18f),
            pt(0.16f, 0.08f),
            pt(0.36f, 0.03f),
            pt(0.64f, 0.03f),
            pt(0.84f, 0.08f),
            pt(0.94f, 0.18f),
            pt(0.94f, 0.96f),
            pt(0.06f, 0.96f),
            pt(0.06f, 0.18f),
        };
        draw->AddConvexPolyFilled(body.data(), 8, pal.fill);
        draw->AddPolyline(body.data(), 8, pal.stroke, ImDrawFlags_Closed, stroke);

        // Top oval emblem band.
        const float rx = bw * 0.24f;
        const float ry = std::max(1.2f, bh * 0.055f);
        const ImVec2 oval = pt(0.50f, 0.17f);
        draw->AddRect(ImVec2(oval.x - rx, oval.y - ry), ImVec2(oval.x + rx, oval.y + ry), pal.detail, ry, 0, std::max(1.0f, stroke * 0.75f));

        const ImVec2 l0 = pt(0.20f, 0.34f);
        const ImVec2 l1 = pt(0.80f, 0.77f);
        const float lr = std::max(1.5f, bh * 0.06f);
        draw->AddRectFilled(l0, l1, pal.label_fill, lr);
        draw->AddRect(l0, l1, pal.detail, lr, 0, std::max(1.0f, stroke * 0.75f));
        if (detailed) {
            draw->AddLine(pt(0.28f, 0.87f), pt(0.72f, 0.87f), pal.detail, std::max(1.0f, stroke * 0.75f));
        }
        return;
    }

    if (kind == CartridgeKind::Gba) {
        // Wide low-profile GBA cart with flared upper shoulders / ears.
        const std::array<ImVec2, 10> body = {
            pt(0.03f, 0.10f),
            pt(0.14f, 0.05f),
            pt(0.86f, 0.05f),
            pt(0.97f, 0.10f),
            pt(0.97f, 0.32f),
            pt(0.91f, 0.34f),
            pt(0.91f, 0.95f),
            pt(0.09f, 0.95f),
            pt(0.09f, 0.34f),
            pt(0.03f, 0.32f),
        };
        // Fill with two convex bands (flared shoulders + lower body).
        const std::array<ImVec2, 6> top_band = {
            pt(0.03f, 0.10f), pt(0.14f, 0.05f), pt(0.86f, 0.05f),
            pt(0.97f, 0.10f), pt(0.97f, 0.32f), pt(0.03f, 0.32f),
        };
        draw->AddConvexPolyFilled(top_band.data(), static_cast<int>(top_band.size()), pal.fill);
        draw->AddRectFilled(pt(0.09f, 0.32f), pt(0.91f, 0.95f), pal.fill);
        draw->AddPolyline(body.data(), static_cast<int>(body.size()), pal.stroke, ImDrawFlags_Closed, stroke);

        // Top curved grip crease and wide horizontal label recess.
        draw->AddLine(pt(0.24f, 0.18f), pt(0.76f, 0.18f), pal.detail, std::max(1.0f, stroke * 0.75f));
        const ImVec2 l0 = pt(0.19f, 0.33f);
        const ImVec2 l1 = pt(0.81f, 0.79f);
        const float lr = std::max(1.0f, bh * 0.05f);
        draw->AddRectFilled(l0, l1, pal.label_fill, lr);
        draw->AddRect(l0, l1, pal.detail, lr, 0, std::max(1.0f, stroke * 0.75f));
        if (detailed) {
            const std::array<ImVec2, 3> arrow = {pt(0.45f, 0.85f), pt(0.55f, 0.85f), pt(0.50f, 0.91f)};
            draw->AddConvexPolyFilled(arrow.data(), 3, pal.detail);
        }
        return;
    }

    // DS & DSi: compact square Game Card with signature 45-degree bottom-right corner notch.
    const std::array<ImVec2, 5> body = {
        pt(0.06f, 0.05f),
        pt(0.94f, 0.05f),
        pt(0.94f, 0.76f),
        pt(0.75f, 0.95f),
        pt(0.06f, 0.95f),
    };
    draw->AddConvexPolyFilled(body.data(), static_cast<int>(body.size()), pal.fill);
    draw->AddPolyline(body.data(), static_cast<int>(body.size()), pal.stroke, ImDrawFlags_Closed, stroke);

    // Thin top lip + clean card sticker.
    draw->AddLine(pt(0.16f, 0.15f), pt(0.84f, 0.15f), pal.detail, std::max(1.0f, stroke * 0.75f));
    const ImVec2 l0 = pt(0.18f, 0.25f);
    const ImVec2 l1 = pt(0.82f, 0.75f);
    const float lr = std::max(1.0f, bh * 0.05f);
    draw->AddRectFilled(l0, l1, pal.label_fill, lr);
    draw->AddRect(l0, l1, pal.detail, lr, 0, std::max(1.0f, stroke * 0.75f));
    if (kind == CartridgeKind::Dsi) {
        const float r = std::max(2.0f, bh * 0.10f);
        const ImVec2 mark = pt(0.67f, 0.41f);
        const std::array<ImVec2, 4> diamond = {
            ImVec2(mark.x, mark.y - r), ImVec2(mark.x + r * 0.75f, mark.y),
            ImVec2(mark.x, mark.y + r), ImVec2(mark.x - r * 0.75f, mark.y),
        };
        draw->AddConvexPolyFilled(diamond.data(), 4, pal.stroke);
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
