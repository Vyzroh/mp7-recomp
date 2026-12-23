// The look of the settings window (settings_ui.cpp), shared with the netplay lobby
// (lobby_ui.cpp): palette, fonts and the hand-drawn controls.
#pragma once

#include <cstddef>
#include <filesystem>

#include "imgui.h"

struct SDL_Renderer;
struct SDL_Texture;

namespace gp7 {

// Palette matching the flat dark mockup with a single saturated blue accent (#1a5cff).
inline constexpr ImVec4 kColBgMain{0.071f, 0.075f, 0.086f, 1.0f};       // #121316
inline constexpr ImVec4 kColBgSidebar{0.086f, 0.090f, 0.106f, 1.0f};    // #16171B
inline constexpr ImVec4 kColBgCard{0.102f, 0.110f, 0.129f, 1.0f};       // #1A1C21
inline constexpr ImVec4 kColBgHover{0.141f, 0.153f, 0.184f, 1.0f};      // #24272F
inline constexpr ImVec4 kColBgActive{0.173f, 0.188f, 0.227f, 1.0f};     // #2C303A
inline constexpr ImVec4 kColBgPopup{0.098f, 0.106f, 0.125f, 0.99f};     // #191B20
inline constexpr ImVec4 kColDivider{0.165f, 0.176f, 0.208f, 1.0f};      // #2A2D35
inline constexpr ImVec4 kColBorder{0.220f, 0.235f, 0.275f, 1.0f};       // #383C46
inline constexpr ImVec4 kColBorderHover{0.310f, 0.333f, 0.388f, 1.0f};  // #4F5563
inline constexpr ImVec4 kColText{0.953f, 0.957f, 0.965f, 1.0f};         // #F3F4F6
inline constexpr ImVec4 kColTextMuted{0.557f, 0.576f, 0.620f, 1.0f};    // #8E939E
inline constexpr ImVec4 kColTextDim{0.463f, 0.482f, 0.525f, 1.0f};      // #767B86
inline constexpr ImVec4 kColAccent{0.102f, 0.361f, 1.000f, 1.0f};       // #1A5CFF
inline constexpr ImVec4 kColAccentHover{0.200f, 0.439f, 1.000f, 1.0f};  // #3370FF
inline constexpr ImVec4 kColAccentActive{0.075f, 0.282f, 0.800f, 1.0f}; // #1348CC
inline constexpr ImVec4 kColAccentSoft{0.102f, 0.361f, 1.000f, 0.14f};
inline constexpr ImVec4 kColGreen{0.204f, 0.780f, 0.349f, 1.0f};        // #34C759
inline constexpr ImVec4 kColError{0.941f, 0.337f, 0.310f, 1.0f};        // #F0564F

struct UiFonts {
  ImFont *regular = nullptr;
  ImFont *semibold = nullptr;
  ImFont *bold = nullptr;
  ImFont *brand = nullptr;
  ImFont *heading = nullptr;
  ImFont *small_reg = nullptr;
  ImFont *small_semi = nullptr;
};

namespace ui {

void ApplyStyle(float scale);
UiFonts LoadFonts(ImGuiIO &io);
void SectionHeader(const char *title, const char *eyebrow, const char *subtitle, const UiFonts &fonts, float scale);
bool PillButton(const char *label, ImVec2 size, bool primary, const UiFonts &fonts, float scale);
// True when Enter was pressed in it.
bool PillInput(const char *id, char *buffer, std::size_t size, float width, const char *hint, float scale);
// The window's own picture as a BMP.
bool SaveScreenshot(SDL_Renderer *renderer, const std::filesystem::path &path);
// The embedded project logo scaled smoothly to `width` pixels wide (caller destroys texture).
SDL_Texture *LoadLogo(SDL_Renderer *renderer, int width);
void DrawFocusRing(ImDrawList *dl, ImVec2 p0, ImVec2 p1, float rounding, float scale);

} // namespace ui
} // namespace gp7
