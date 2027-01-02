#pragma once

// Colours and minimal vector cartridge marks shared by the app's pages.

#include "imgui.h"

#include <cstdint>
#include <string_view>

namespace emugbds::frontend {

ImVec4 Rgb(uint32_t rgb, float alpha = 1.0f);

// Neutral greys with one violet. Text keeps at least 4.5:1 contrast on every background it is drawn on.
// `scale`: 1 on an ordinary screen, 1.5 where Windows shows everything at 150%.
void ApplyTheme(bool light, float scale);
float Px(float at_100_percent); // a size that is written down as pixels, at the scale in use
ImVec4 ErrorColor();

// The one button on a page that does what the page is for.
bool PrimaryButton(const char* label);

// "Cancel", also by Esc. It has the keyboard first, so Enter by habit changes nothing.
bool CancelButton(const char* label = "Cancel");

struct StartColors {
    ImVec4 lavender, cyan, rose;
    ImVec4 button, button_hover, on_button;
};
StartColors GetStartColors(bool light);

enum class CartridgeKind { Gb, Gbc, Gba, Ds, Dsi };

CartridgeKind CartridgeKindForExtension(std::string_view extension);
const char* CartridgeLabel(CartridgeKind kind);

// Width-to-height ratio of a cartridge silhouette, for layout spacing.
float CartridgeAspect(CartridgeKind kind);

// Minimal line-and-tint vector cartridge centred at `center`, scaled to `height` pixels.
// Optional `shell_rgb` (0xRRGGBB) overrides the default shell tint for iconic colored carts.
void DrawCartridgeIcon(ImDrawList* draw, CartridgeKind kind, ImVec2 center, float height, bool light,
                       bool muted = false, uint32_t shell_rgb = 0u);

// Small 4-point vector diamond accent (used for subtle hover feedback without glow).
void DrawCrystalDiamond(ImDrawList* draw, ImVec2 center, float radius, const ImVec4& color);

} // namespace emugbds::frontend
