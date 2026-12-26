#pragma once

// Colours and pixel pictures shared by the app's pages.

#include "imgui.h"

#include <array>
#include <cstdint>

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

// Pixel pictures: '#' is the main colour, 'o' the second one.
using PixelArt = std::array<const char*, 9>; // rows; null after the last
constexpr PixelArt kGbaCartridge = {"#############", "#############", "##ooooooooo##", "##ooooooooo##", "##ooooooooo##",
    "#############", " ########### ", " ##o#o#o#o## "};
constexpr PixelArt kDsCard = {"######## ", "#########", "#ooooooo#", "#ooooooo#", "#ooooooo#", "#########", "##o#o#o##", "#########"};
constexpr PixelArt kSparkle = {"  #  ", "  #  ", "##o##", "  #  ", "  #  "};
constexpr PixelArt kSmallSparkle = {" # ", "#o#", " # "};

float PixelWidth(const PixelArt& art);
float PixelHeight(const PixelArt& art);
void DrawPixels(ImDrawList* draw, const PixelArt& art, ImVec2 at, float pixel, const ImVec4& main, const ImVec4& second);

} // namespace emugbds::frontend
