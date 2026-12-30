#include "settings_ui.hpp"
#include "logo_png.hpp"

#include "controls_config.hpp"
#include "local_addresses.hpp"
#include "settings_config.hpp"
#include "settings_widgets.hpp"

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace gp7 {
namespace {

// True while the focused widget uses Enter itself (a binding pill, a text field, a netplay
// button, any control the keyboard has navigated to): the window's own "Enter = Play" must
// leave the key alone then. Set while drawing, read by the next pass of the event loop.
bool g_enter_local = false;

// ImGui's InvisibleButton is skipped by keyboard/gamepad navigation unless asked; every
// control of this window is drawn by hand on top of one, and all of them are nav stops.
bool NavButton(const char *id, const ImVec2 &size) {
  const bool pressed = ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
  if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible)
    g_enter_local = true;
  return pressed;
}

struct ChoiceItem {
  const char *value;
  const char *label;
};

constexpr ChoiceItem kCompileModeChoices[] = {
    {"play", "Play while compiling"},
    {"first", "Compile everything first"},
};

#if defined(_WIN32)
constexpr ChoiceItem kBackendChoices[] = {
    {"Vulkan", "Vulkan"},
    {"D3D12", "Direct3D 12"},
    {"D3D", "Direct3D 11"},
};
#endif

constexpr ChoiceItem kResolutionChoices[] = {
    {"640x528", "1x Native (640x528)"},
    {"1280x720", "2x (1280x720)"},
    {"1920x1080", "3x (1920x1080)"},
    {"2560x1440", "4x (2560x1440)"},
    {"3840x2160", "6x (4K)"},
    {"5120x2880", "8x (5120x2880)"},
    {"auto", "Auto (Match Window)"},
};

constexpr ChoiceItem kAspectChoices[] = {
    {"auto", "Original 4:3"},
    {"16:9", "16:9 Widescreen"},
    {"stretch", "Stretch to Window"},
};

constexpr ChoiceItem kVsyncChoices[] = {
    {"false", "Off (Recommended for VRR)"},
    {"true", "On (Fixed 60 Hz)"},
};

constexpr ChoiceItem kFrameCapChoices[] = {
    {"60", "60 FPS (Native)"},
    {"30", "30 FPS (Low-End)"},
};

constexpr ChoiceItem kDisplayModeChoices[] = {
    {"true", "Fullscreen"},
    {"false", "Windowed"},
};

constexpr ChoiceItem kAaChoices[] = {
    {"none", "Off"},
    {"msaa2", "2x MSAA"},
    {"msaa4", "4x MSAA"},
    {"msaa8", "8x MSAA"},
    {"ssaa2", "2x SSAA"},
    {"ssaa4", "4x SSAA"},
    {"ssaa8", "8x SSAA"},
};

constexpr ChoiceItem kAfChoices[] = {
    {"default", "Game Default"},
    {"2x", "2x"},
    {"4x", "4x"},
    {"8x", "8x"},
    {"16x", "16x"},
};

constexpr ChoiceItem kScalingChoices[] = {
    {"default", "Default"},
    {"bilinear", "Bilinear"},
    {"bicubic", "Bicubic"},
    {"sharp_bilinear", "Sharp Bilinear"},
    {"area", "Area Sampling"},
};

constexpr ChoiceItem kShaderChoices[] = {
    {"hybrid", "Hybrid UberShaders"},
    {"async_skip", "Async Skip Drawing"},
};

constexpr ChoiceItem kAudioOutputChoices[] = {
    {"false", "Enabled (Cubeb)"},
    {"true", "Muted"},
};

constexpr ChoiceItem kLanguageChoices[] = {
    {"english", "English"},
    {"german", "Deutsch"},
    {"french", "Français"},
    {"spanish", "Español"},
    {"italian", "Italiano"},
};

constexpr ChoiceItem kNetBufferChoices[] = {
    {"auto", "Auto (Recommended)"},
    {"2", "2 frames (LAN)"},
    {"4", "4 frames"},
    {"6", "6 frames"},
    {"8", "8 frames (Slow connection)"},
};

constexpr ChoiceItem kMicChoices[] = {
    {"true", "Enabled (System Mic)"},
    {"false", "Disabled"},
};

enum class Tab {
  Display = 0,
  Quality = 1,
  Audio = 2,
  Controls = 3,
  Multiplayer = 4,
  Randomizer = 5,
};
constexpr int kTabCount = 6;

const char *TabName(Tab tab) {
  switch (tab) {
    case Tab::Display: return "Display";
    case Tab::Quality: return "Quality";
    case Tab::Audio: return "Audio";
    case Tab::Controls: return "Controls";
    case Tab::Multiplayer: return "Multiplayer";
    case Tab::Randomizer: return "Randomizer (WIP)";
  }
  return "";
}

const char *TabEyebrow(Tab tab) {
  switch (tab) {
    case Tab::Display: return "01 // DISPLAY";
    case Tab::Quality: return "02 // QUALITY";
    case Tab::Audio: return "03 // AUDIO";
    case Tab::Controls: return "04 // CONTROLS";
    case Tab::Multiplayer: return "05 // MULTIPLAYER";
    case Tab::Randomizer: return "06 // RANDOMIZER (WIP)";
  }
  return "";
}

const char *TabScreenshotName(Tab tab) {
  switch (tab) {
    case Tab::Display: return "01_display.bmp";
    case Tab::Quality: return "02_quality.bmp";
    case Tab::Audio: return "03_audio.bmp";
    case Tab::Controls: return "04_controls.bmp";
    case Tab::Multiplayer: return "05_multiplayer.bmp";
    case Tab::Randomizer: return "06_randomizer.bmp";
  }
  return "tab.bmp";
}

std::optional<Tab> ParseTabName(std::string_view name) {
  if (name == "display" || name == "Display")
    return Tab::Display;
  if (name == "quality" || name == "Quality")
    return Tab::Quality;
  if (name == "audio" || name == "Audio")
    return Tab::Audio;
  if (name == "controls" || name == "Controls")
    return Tab::Controls;
  if (name == "multiplayer" || name == "Multiplayer")
    return Tab::Multiplayer;
  if (name == "randomizer" || name == "Randomizer" || name == "randomizer_wip")
    return Tab::Randomizer;
  return std::nullopt;
}

void ApplyStyle(float scale) {
  ImGuiStyle &style = ImGui::GetStyle();
  style = ImGuiStyle();
  ImGui::StyleColorsDark(&style);

  style.WindowPadding = ImVec2(0.0f, 0.0f);
  style.FramePadding = ImVec2(14.0f, 7.0f);
  style.ItemSpacing = ImVec2(10.0f, 10.0f);
  style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
  style.ScrollbarSize = 8.0f;
  style.WindowBorderSize = 0.0f;
  style.ChildBorderSize = 0.0f;
  style.PopupBorderSize = 1.0f;
  style.FrameBorderSize = 1.0f;
  style.WindowRounding = 0.0f;
  style.ChildRounding = 10.0f;
  style.FrameRounding = 8.0f;
  style.PopupRounding = 10.0f;
  style.ScrollbarRounding = 8.0f;
  style.GrabRounding = 12.0f;
  style.TabRounding = 8.0f;

  ImVec4 *c = style.Colors;
  c[ImGuiCol_WindowBg] = kColBgMain;
  c[ImGuiCol_ChildBg] = kColBgMain;
  c[ImGuiCol_PopupBg] = kColBgPopup;
  c[ImGuiCol_Border] = kColDivider;
  c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_Text] = kColText;
  c[ImGuiCol_TextDisabled] = kColTextMuted;
  c[ImGuiCol_FrameBg] = kColBgCard;
  c[ImGuiCol_FrameBgHovered] = kColBgHover;
  c[ImGuiCol_FrameBgActive] = kColBgActive;
  c[ImGuiCol_Button] = kColBgCard;
  c[ImGuiCol_ButtonHovered] = kColBgHover;
  c[ImGuiCol_ButtonActive] = kColBgActive;
  c[ImGuiCol_Header] = kColAccent;
  c[ImGuiCol_HeaderHovered] = kColAccentHover;
  c[ImGuiCol_HeaderActive] = kColAccentActive;
  c[ImGuiCol_CheckMark] = kColAccent;
  c[ImGuiCol_SliderGrab] = kColAccent;
  c[ImGuiCol_SliderGrabActive] = kColAccentHover;
  c[ImGuiCol_Separator] = kColDivider;
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = ImVec4(0.24f, 0.26f, 0.31f, 0.85f);
  c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.34f, 0.37f, 0.43f, 0.95f);
  c[ImGuiCol_ScrollbarGrabActive] = kColAccent;
  c[ImGuiCol_NavCursor] = ImVec4(0, 0, 0, 0);  // the controls draw their own focus ring (DrawFocusRing)
  c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.02f, 0.02f, 0.03f, 0.72f);

  style.ScaleAllSizes(scale);
  style.FontScaleDpi = scale;
}

float DrawTrackedText(ImDrawList *dl, ImFont *font, float font_size, ImVec2 pos,
                      ImU32 color, const char *text, float tracking) {
  float x = pos.x;
  const char *p = text;
  char ch[2] = {0, 0};
  while (*p) {
    ch[0] = *p;
    dl->AddText(font, font_size, ImVec2(x, pos.y), color, ch);
    x += font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, ch).x + (p[1] ? tracking : 0.0f);
    ++p;
  }
  return x - pos.x;
}

float MeasureTrackedText(ImFont *font, float font_size, const char *text, float tracking) {
  float w = 0.0f;
  const char *p = text;
  char ch[2] = {0, 0};
  while (*p) {
    ch[0] = *p;
    w += font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, ch).x + (p[1] ? tracking : 0.0f);
    ++p;
  }
  return w;
}

ImVec2 CalcTextSize(ImFont *font, float font_size, const char *text) {
  return font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, text);
}

void DrawCaretDown(ImDrawList *dl, ImVec2 center, float size, ImU32 color) {
  const float hw = size;
  const float hh = size * 0.55f;
  dl->AddTriangleFilled(
      ImVec2(center.x - hw, center.y - hh * 0.5f),
      ImVec2(center.x + hw, center.y - hh * 0.5f),
      ImVec2(center.x, center.y + hh),
      color);
}

void DrawFocusRing(ImDrawList *dl, ImVec2 p0, ImVec2 p1, float rounding, float scale) {
  const float pad = 2.0f * scale;
  dl->AddRect(ImVec2(p0.x - pad, p0.y - pad), ImVec2(p1.x + pad, p1.y + pad),
              ImGui::ColorConvertFloat4ToU32(kColAccent), rounding + pad, 0, 2.0f * scale);
}

bool DrawPillButton(const char *label, ImVec2 size, bool primary, const UiFonts &fonts,
                    float scale, float horizontal_pad = 18.0f) {
  ImFont *font = primary ? fonts.semibold : fonts.regular;
  const float font_size = ImGui::GetFontSize();
  const ImVec2 text_sz = CalcTextSize(font, font_size, label);
  const float w = (size.x > 0.0f) ? size.x : (text_sz.x + horizontal_pad * 2.0f * scale);
  const float h = (size.y > 0.0f) ? size.y : (36.0f * scale);

  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 p1(p0.x + w, p0.y + h);
  const bool pressed = NavButton(label, ImVec2(w, h));
  const bool hovered = ImGui::IsItemHovered();
  const bool held = ImGui::IsItemActive();
  const bool focused = ImGui::IsItemFocused();

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float rounding = h * 0.5f;

  ImVec4 fill;
  ImVec4 border;
  ImVec4 text_col = kColText;
  if (primary) {
    fill = held ? kColAccentActive : (hovered ? kColAccentHover : kColAccent);
    border = fill;
    text_col = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
  } else {
    fill = held ? kColBgActive : (hovered ? kColBgHover : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    border = hovered ? kColBorderHover : kColBorder;
    text_col = kColText;
  }

  dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(fill), rounding);
  if (!primary)
    dl->AddRect(p0, p1, ImGui::ColorConvertFloat4ToU32(border), rounding, 0, 1.0f);
  if (focused && ImGui::GetIO().NavVisible)
    DrawFocusRing(dl, p0, p1, rounding, scale);

  const ImVec2 text_pos(p0.x + (w - text_sz.x) * 0.5f, p0.y + (h - text_sz.y) * 0.5f - 0.5f * scale);
  dl->AddText(font, font_size, text_pos, ImGui::ColorConvertFloat4ToU32(text_col), label);
  return pressed;
}

template <std::size_t N>
bool DrawPillCombo(const char *id, const ChoiceItem (&choices)[N], std::string &current_value,
                   const UiFonts &fonts, float scale, bool disabled = false) {
  const char *preview = choices[0].label;
  for (const ChoiceItem &c : choices) {
    if (current_value == c.value) {
      preview = c.label;
      break;
    }
  }

  ImFont *font = fonts.semibold;
  const float font_size = ImGui::GetFontSize() * 0.92f;
  const ImVec2 text_sz = CalcTextSize(font, font_size, preview);
  const float pad_l = 16.0f * scale;
  const float pad_r = 14.0f * scale;
  const float caret_gap = 10.0f * scale;
  const float caret_w = 8.0f * scale;
  const float h = 32.0f * scale;
  const float w = pad_l + text_sz.x + caret_gap + caret_w + pad_r;

  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 p1(p0.x + w, p0.y + h);

  ImGui::PushID(id);
  const bool pressed = !disabled && NavButton("##pill_combo_btn", ImVec2(w, h));
  if (disabled)
    ImGui::Dummy(ImVec2(w, h));
  const bool hovered = !disabled && ImGui::IsItemHovered();
  const bool held = !disabled && ImGui::IsItemActive();
  const bool focused = !disabled && ImGui::IsItemFocused();

  const char *popup_id = "##pill_combo_popup";
  if (pressed)
    ImGui::OpenPopup(popup_id);
  const bool popup_open = !disabled && ImGui::IsPopupOpen(popup_id);

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float rounding = h * 0.5f;
  const ImVec4 fill = disabled
      ? ImVec4(kColBgCard.x, kColBgCard.y, kColBgCard.z, 0.55f)
      : ((held || popup_open) ? kColBgActive : (hovered ? kColBgHover : kColBgCard));
  const ImVec4 border = disabled
      ? ImVec4(kColDivider.x, kColDivider.y, kColDivider.z, 0.75f)
      : (popup_open ? kColAccent : (hovered ? kColBorderHover : kColBorder));
  const ImVec4 text_col = disabled ? kColTextDim : kColText;
  const ImVec4 caret_col = disabled ? kColTextDim : kColTextMuted;

  dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(fill), rounding);
  dl->AddRect(p0, p1, ImGui::ColorConvertFloat4ToU32(border), rounding, 0,
              popup_open ? 1.5f * scale : 1.0f);
  if (focused && ImGui::GetIO().NavVisible)
    DrawFocusRing(dl, p0, p1, rounding, scale);

  dl->AddText(font, font_size,
              ImVec2(p0.x + pad_l, p0.y + (h - text_sz.y) * 0.5f - 0.5f * scale),
              ImGui::ColorConvertFloat4ToU32(text_col), preview);
  DrawCaretDown(dl, ImVec2(p1.x - pad_r - caret_w * 0.5f, p0.y + h * 0.5f + 0.5f * scale),
                3.4f * scale, ImGui::ColorConvertFloat4ToU32(caret_col));

  bool changed = false;
  float popup_w = w;
  for (const ChoiceItem &c : choices) {
    const float cw = CalcTextSize(fonts.regular, ImGui::GetFontSize(), c.label).x + 36.0f * scale;
    popup_w = std::max(popup_w, cw);
  }
  const ImGuiViewport *vp = ImGui::GetMainViewport();
  float popup_x = p1.x - popup_w;
  if (popup_x < vp->Pos.x + 12.0f * scale)
    popup_x = p0.x;
  ImGui::SetNextWindowPos(ImVec2(popup_x, p1.y + 6.0f * scale), ImGuiCond_Appearing);
  ImGui::SetNextWindowSizeConstraints(ImVec2(popup_w, 0.0f), ImVec2(popup_w + 40.0f * scale, 320.0f * scale));

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f * scale, 6.0f * scale));
  ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 10.0f * scale);
  ImGui::PushStyleColor(ImGuiCol_Border, kColBorder);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, kColBgPopup);
  if (ImGui::BeginPopup(popup_id)) {
    for (const ChoiceItem &c : choices) {
      const bool selected = (current_value == c.value);
      if (selected) {
        ImGui::PushStyleColor(ImGuiCol_Header, kColAccent);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, kColAccentHover);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, kColAccentActive);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
      } else {
        ImGui::PushStyleColor(ImGuiCol_Header, kColBgHover);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, kColBgHover);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, kColBgActive);
        ImGui::PushStyleColor(ImGuiCol_Text, kColText);
      }
      ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f * scale);
      if (ImGui::Selectable(c.label, selected, ImGuiSelectableFlags_None, ImVec2(0.0f, 28.0f * scale))) {
        if (current_value != c.value) {
          current_value = c.value;
          changed = true;
        }
        ImGui::CloseCurrentPopup();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        break;
      }
      if (selected)
        ImGui::SetItemDefaultFocus();
      ImGui::PopStyleVar();
      ImGui::PopStyleColor(4);
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleColor(2);
  ImGui::PopStyleVar(2);
  ImGui::PopID();
  return changed;
}

bool DrawToggleSwitch(const char *id, bool &value, float scale) {
  const float w = 44.0f * scale;
  const float h = 24.0f * scale;
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 p1(p0.x + w, p0.y + h);

  ImGui::PushID(id);
  const bool pressed = NavButton("##toggle", ImVec2(w, h));
  if (pressed)
    value = !value;
  const bool hovered = ImGui::IsItemHovered();
  const bool focused = ImGui::IsItemFocused();
  ImGui::PopID();

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float radius = h * 0.5f;
  const ImVec4 track_col = value
      ? (hovered ? kColAccentHover : kColAccent)
      : (hovered ? kColBgHover : ImVec4(0.165f, 0.176f, 0.208f, 1.0f));
  dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(track_col), radius);
  if (!value)
    dl->AddRect(p0, p1, ImGui::ColorConvertFloat4ToU32(kColBorder), radius, 0, 1.0f);
  if (focused && ImGui::GetIO().NavVisible)
    DrawFocusRing(dl, p0, p1, radius, scale);

  const float knob_r = radius - 3.0f * scale;
  const float knob_cx = value ? (p1.x - radius) : (p0.x + radius);
  const float knob_cy = p0.y + radius;
  dl->AddCircleFilled(ImVec2(knob_cx, knob_cy), knob_r, IM_COL32(255, 255, 255, 255), 24);
  return pressed;
}

bool DrawVolumeSlider(const char *id, int &value, const UiFonts &fonts, float scale,
                      int max_value = 100, int step = 5) {
  const float track_w = 220.0f * scale;
  const float hit_h = 28.0f * scale;
  const float label_w = 46.0f * scale;
  const ImVec2 p0 = ImGui::GetCursorScreenPos();

  ImGui::PushID(id);
  NavButton("##vol_slider", ImVec2(track_w, hit_h));
  const bool active = ImGui::IsItemActive();
  const bool hovered = ImGui::IsItemHovered();
  const bool focused = ImGui::IsItemFocused();

  bool changed = false;
  if (active) {
    const float knob_pad = 8.0f * scale;
    const float frac = std::clamp(
        (ImGui::GetIO().MousePos.x - (p0.x + knob_pad)) / (track_w - knob_pad * 2.0f),
        0.0f, 1.0f);
    const int new_val = static_cast<int>(std::lround(frac * static_cast<float>(max_value)));
    if (new_val != value) {
      value = new_val;
      changed = true;
    }
  }
  if (focused) {
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft)) {
      value = std::clamp(value - step, 0, max_value);
      changed = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight)) {
      value = std::clamp(value + step, 0, max_value);
      changed = true;
    }
  }
  ImGui::PopID();

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float knob_r = 8.0f * scale;
  const float track_h = 6.0f * scale;
  const float cy = p0.y + hit_h * 0.5f;
  const float t0_x = p0.x + knob_r;
  const float t1_x = p0.x + track_w - knob_r;
  const float frac = std::clamp(static_cast<float>(value) / static_cast<float>(max_value), 0.0f, 1.0f);
  const float fill_x = t0_x + (t1_x - t0_x) * frac;

  // Track background
  dl->AddRectFilled(ImVec2(t0_x, cy - track_h * 0.5f), ImVec2(t1_x, cy + track_h * 0.5f),
                    ImGui::ColorConvertFloat4ToU32(kColDivider), track_h * 0.5f);
  // Active blue fill
  if (frac > 0.0f) {
    dl->AddRectFilled(ImVec2(t0_x, cy - track_h * 0.5f), ImVec2(fill_x, cy + track_h * 0.5f),
                      ImGui::ColorConvertFloat4ToU32(hovered || active ? kColAccentHover : kColAccent),
                      track_h * 0.5f);
  }
  // White circular knob
  dl->AddCircleFilled(ImVec2(fill_x, cy), knob_r, IM_COL32(255, 255, 255, 255), 24);
  if (hovered || active)
    dl->AddCircle(ImVec2(fill_x, cy), knob_r + 2.0f * scale,
                  ImGui::ColorConvertFloat4ToU32(ImVec4(kColAccent.x, kColAccent.y, kColAccent.z, 0.45f)),
                  24, 2.0f * scale);
  if (focused && ImGui::GetIO().NavVisible)
    DrawFocusRing(dl, p0, ImVec2(p0.x + track_w, p0.y + hit_h), 12.0f * scale, scale);

  // Percentage label to the right
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%d%%", value);
  const float font_size = ImGui::GetFontSize() * 0.92f;
  const ImVec2 tsz = CalcTextSize(fonts.semibold, font_size, buf);
  dl->AddText(fonts.semibold, font_size,
              ImVec2(p0.x + track_w + 14.0f * scale, cy - tsz.y * 0.5f - 0.5f * scale),
              ImGui::ColorConvertFloat4ToU32(kColText), buf);
  (void)label_w;
  return changed;
}

void DrawHorizontalDivider(float width, ImU32 color) {
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  dl->AddLine(ImVec2(p.x, p.y), ImVec2(p.x + width, p.y), color, 1.0f);
  ImGui::Dummy(ImVec2(0.0f, 1.0f));
}

// Round "(i)" info button, navigable by mouse, keyboard Enter, and gamepad A.
bool DrawInfoButton(const char *id, const UiFonts &fonts, float scale) {
  const float d = 20.0f * scale;
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 center(p0.x + d * 0.5f, p0.y + d * 0.5f);

  ImGui::PushID(id);
  const bool pressed = NavButton("##info_btn", ImVec2(d, d));
  const bool hovered = ImGui::IsItemHovered();
  const bool held = ImGui::IsItemActive();
  const bool focused = ImGui::IsItemFocused();
  ImGui::PopID();

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const ImVec4 fill = held ? kColBgActive : (hovered ? kColBgHover : kColBgCard);
  const ImVec4 border = hovered ? kColAccentHover : kColBorder;
  dl->AddCircleFilled(center, d * 0.5f, ImGui::ColorConvertFloat4ToU32(fill), 24);
  dl->AddCircle(center, d * 0.5f, ImGui::ColorConvertFloat4ToU32(border), 24, 1.0f);
  if (focused && ImGui::GetIO().NavVisible)
    DrawFocusRing(dl, p0, ImVec2(p0.x + d, p0.y + d), d * 0.5f, scale);

  const float fsz = fonts.small_semi->LegacySize;
  const ImVec2 tsz = CalcTextSize(fonts.small_semi, fsz, "i");
  dl->AddText(fonts.small_semi, fsz,
              ImVec2(center.x - tsz.x * 0.5f, center.y - tsz.y * 0.5f - 0.5f * scale),
              ImGui::ColorConvertFloat4ToU32(hovered ? kColText : kColTextMuted), "i");
  return pressed;
}

std::string FormatCompileStatusLine(const PackStatus &status, const std::string &compile_mode) {
  if (!status.valid)
    return "Choose whether remaining boards and minigames compile while you play or before starting.";
  if (status.AllReady())
    return "Everything is compiled";
  const int eta = (compile_mode == "first") ? status.eta_full : status.eta_background;
  std::string line = std::to_string(status.ready) + " of " + std::to_string(status.total) + " parts ready";
  if (eta >= 0)
    line += ", " + FormatApproxTime(eta) + " left";
  else
    line += ", time not measured yet";
  return line;
}

// First row of the Display tab: Game Compilation dropdown, round (i) button, and status line.
// Returns true when the (i) button was activated.
bool DrawCompileModeRow(std::string &compile_mode, const PackStatus &status,
                        const UiFonts &fonts, float scale, float row_pad_y, bool show_divider) {
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 row_pos = ImGui::GetCursorScreenPos();
  const bool disabled = status.AllReady();

  const char *preview = kCompileModeChoices[0].label;
  for (const ChoiceItem &c : kCompileModeChoices) {
    if (compile_mode == c.value) {
      preview = c.label;
      break;
    }
  }
  const float pill_font_size = ImGui::GetFontSize() * 0.92f;
  const float pill_w = CalcTextSize(fonts.semibold, pill_font_size, preview).x +
                       (16.0f + 10.0f + 8.0f + 14.0f) * scale;
  const float pill_h = 32.0f * scale;
  const float left_max_w = std::max(140.0f * scale, avail_w - pill_w - 28.0f * scale);

  const char *label = "Game Compilation";
  const std::string status_line = FormatCompileStatusLine(status, compile_mode);

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float title_sz = ImGui::GetFontSize();
  const float help_sz = ImGui::GetFontSize() * 0.88f;
  const ImVec2 title_rect = CalcTextSize(fonts.semibold, title_sz, label);
  const ImVec2 help_rect =
      fonts.regular->CalcTextSizeA(help_sz, left_max_w, left_max_w, status_line.c_str());
  const float text_gap = 4.0f * scale;
  const float text_block_h = title_sz + text_gap + help_rect.y;
  const float inner_h = std::max(text_block_h, pill_h);
  const float row_h = inner_h + row_pad_y * 2.0f;

  const float text_top = row_pos.y + (row_h - text_block_h) * 0.5f;
  dl->AddText(fonts.semibold, title_sz, ImVec2(row_pos.x, text_top),
              ImGui::ColorConvertFloat4ToU32(kColText), label);

  const float info_d = 20.0f * scale;
  ImGui::SetCursorScreenPos(ImVec2(row_pos.x + title_rect.x + 8.0f * scale,
                                   text_top + (title_sz - info_d) * 0.5f));
  const bool info_clicked = DrawInfoButton("compile_info", fonts, scale);

  const ImVec4 status_col = status.AllReady() ? kColGreen : kColTextMuted;
  dl->AddText(fonts.regular, help_sz, ImVec2(row_pos.x, text_top + title_sz + text_gap),
              ImGui::ColorConvertFloat4ToU32(status_col), status_line.c_str(), nullptr, left_max_w);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x + avail_w - pill_w,
                                   row_pos.y + (row_h - pill_h) * 0.5f));
  DrawPillCombo("compile_mode", kCompileModeChoices, compile_mode, fonts, scale, disabled);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x, row_pos.y + row_h));
  if (show_divider)
    DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
  else
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
  return info_clicked;
}

template <std::size_t N>
void DrawChoiceRow(const char *label, const char *help, const char *id,
                   const ChoiceItem (&choices)[N], std::string &current_value,
                   const UiFonts &fonts, float scale, float row_pad_y, bool show_divider) {
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 row_pos = ImGui::GetCursorScreenPos();

  // Pre-measure pill width so left help line wraps only if really narrow.
  const char *preview = choices[0].label;
  for (const ChoiceItem &c : choices) {
    if (current_value == c.value) {
      preview = c.label;
      break;
    }
  }
  const float pill_font_size = ImGui::GetFontSize() * 0.92f;
  const float pill_w = CalcTextSize(fonts.semibold, pill_font_size, preview).x +
                       (16.0f + 10.0f + 8.0f + 14.0f) * scale;
  const float pill_h = 32.0f * scale;
  const float left_max_w = std::max(140.0f * scale, avail_w - pill_w - 28.0f * scale);

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float title_sz = ImGui::GetFontSize();
  const float help_sz = ImGui::GetFontSize() * 0.88f;
  const ImVec2 help_rect = fonts.regular->CalcTextSizeA(help_sz, left_max_w, left_max_w, help);
  const float text_gap = 4.0f * scale;
  const float text_block_h = title_sz + text_gap + help_rect.y;
  const float inner_h = std::max(text_block_h, pill_h);
  const float row_h = inner_h + row_pad_y * 2.0f;

  const float text_top = row_pos.y + (row_h - text_block_h) * 0.5f;
  dl->AddText(fonts.semibold, title_sz, ImVec2(row_pos.x, text_top),
              ImGui::ColorConvertFloat4ToU32(kColText), label);
  dl->AddText(fonts.regular, help_sz, ImVec2(row_pos.x, text_top + title_sz + text_gap),
              ImGui::ColorConvertFloat4ToU32(kColTextMuted), help, nullptr, left_max_w);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x + avail_w - pill_w,
                                   row_pos.y + (row_h - pill_h) * 0.5f));
  DrawPillCombo(id, choices, current_value, fonts, scale);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x, row_pos.y + row_h));
  if (show_divider)
    DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
  else
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void DrawBoolChoiceRow(const char *label, const char *help, const char *id,
                       const ChoiceItem (&choices)[2], bool &current_value,
                       const UiFonts &fonts, float scale, float row_pad_y, bool show_divider) {
  std::string str_val = current_value ? "true" : "false";
  DrawChoiceRow(label, help, id, choices, str_val, fonts, scale, row_pad_y, show_divider);
  current_value = (str_val == "true");
}

void DrawToggleRow(const char *label, const char *help, const char *id,
                   bool &value, const UiFonts &fonts, float scale, float row_pad_y,
                   bool show_divider) {
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 row_pos = ImGui::GetCursorScreenPos();
  const float toggle_w = 44.0f * scale;
  const float toggle_h = 24.0f * scale;
  const float left_max_w = std::max(140.0f * scale, avail_w - toggle_w - 28.0f * scale);

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float title_sz = ImGui::GetFontSize();
  const float help_sz = ImGui::GetFontSize() * 0.88f;
  const ImVec2 help_rect = fonts.regular->CalcTextSizeA(help_sz, left_max_w, left_max_w, help);
  const float text_gap = 4.0f * scale;
  const float text_block_h = title_sz + text_gap + help_rect.y;
  const float inner_h = std::max(text_block_h, toggle_h);
  const float row_h = inner_h + row_pad_y * 2.0f;

  const float text_top = row_pos.y + (row_h - text_block_h) * 0.5f;
  dl->AddText(fonts.semibold, title_sz, ImVec2(row_pos.x, text_top),
              ImGui::ColorConvertFloat4ToU32(kColText), label);
  dl->AddText(fonts.regular, help_sz, ImVec2(row_pos.x, text_top + title_sz + text_gap),
              ImGui::ColorConvertFloat4ToU32(kColTextMuted), help, nullptr, left_max_w);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x + avail_w - toggle_w,
                                   row_pos.y + (row_h - toggle_h) * 0.5f));
  DrawToggleSwitch(id, value, scale);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x, row_pos.y + row_h));
  if (show_divider)
    DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
  else
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void DrawVolumeRow(const char *label, const char *help, const char *id,
                   int &value, const UiFonts &fonts, float scale, float row_pad_y,
                   bool show_divider, int max_value = 100, int step = 5) {
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 row_pos = ImGui::GetCursorScreenPos();
  const float ctrl_w = (220.0f + 14.0f + 42.0f) * scale;
  const float ctrl_h = 28.0f * scale;
  const float left_max_w = std::max(140.0f * scale, avail_w - ctrl_w - 28.0f * scale);

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float title_sz = ImGui::GetFontSize();
  const float help_sz = ImGui::GetFontSize() * 0.88f;
  const ImVec2 help_rect = fonts.regular->CalcTextSizeA(help_sz, left_max_w, left_max_w, help);
  const float text_gap = 4.0f * scale;
  const float text_block_h = title_sz + text_gap + help_rect.y;
  const float inner_h = std::max(text_block_h, ctrl_h);
  const float row_h = inner_h + row_pad_y * 2.0f;

  const float text_top = row_pos.y + (row_h - text_block_h) * 0.5f;
  dl->AddText(fonts.semibold, title_sz, ImVec2(row_pos.x, text_top),
              ImGui::ColorConvertFloat4ToU32(kColText), label);
  dl->AddText(fonts.regular, help_sz, ImVec2(row_pos.x, text_top + title_sz + text_gap),
              ImGui::ColorConvertFloat4ToU32(kColTextMuted), help, nullptr, left_max_w);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x + avail_w - ctrl_w,
                                   row_pos.y + (row_h - ctrl_h) * 0.5f));
  DrawVolumeSlider(id, value, fonts, scale, max_value, step);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x, row_pos.y + row_h));
  if (show_divider)
    DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
  else
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void DrawPresetsBar(SettingsValues &settings, const UiFonts &fonts, float scale) {
  const auto active = DetectPerformancePreset(settings);
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const float pad_x = 14.0f * scale;
  const float pad_top = 20.0f * scale;
  const float pad_bot = 14.0f * scale;
  const float card_h = 54.0f * scale;
  const float box_h = pad_top + card_h + pad_bot;
  const float rounding = 10.0f * scale;

  const ImVec2 box_p0 = ImGui::GetCursorScreenPos();
  const ImVec2 box_p1(box_p0.x + avail_w, box_p0.y + box_h);
  ImDrawList *dl = ImGui::GetWindowDrawList();

  // Outer rounded group border with top break for "Performance Presets" title.
  const ImU32 border_col = ImGui::ColorConvertFloat4ToU32(kColDivider);
  const ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(kColBgMain);
  dl->AddRect(box_p0, box_p1, border_col, rounding, 0, 1.0f);

  const char *group_title = "Performance Presets";
  const float gt_size = fonts.small_semi->LegacySize;
  const ImVec2 gt_sz = CalcTextSize(fonts.small_semi, gt_size, group_title);
  const float gt_x = box_p0.x + 14.0f * scale;
  const float gt_y = box_p0.y - gt_sz.y * 0.5f;
  dl->AddRectFilled(ImVec2(gt_x - 8.0f * scale, box_p0.y - 2.0f * scale),
                    ImVec2(gt_x + gt_sz.x + 8.0f * scale, box_p0.y + 4.0f * scale),
                    bg_col);
  dl->AddText(fonts.small_semi, gt_size, ImVec2(gt_x, gt_y),
              ImGui::ColorConvertFloat4ToU32(kColText), group_title);

  struct PresetDef {
    PerformancePreset id;
    const char *title;
    const char *desc;
  };
  constexpr PresetDef kPresets[] = {
      {PerformancePreset::LowEnd, "Low-end PC", "1x Native, No AA, 60 FPS"},
      {PerformancePreset::Balanced, "Balanced", "2x (720p), Default AA/AF, 60 FPS"},
      {PerformancePreset::High, "High", "4x (1440p), 4x MSAA, 16x AF, 60 FPS"},
      {PerformancePreset::Ultra, "Ultra", "6x (4K), 8x MSAA, 16x AF, 60 FPS"},
  };

  constexpr int kPresetCount = 4;
  const float gap = 12.0f * scale;
  const float inner_w = avail_w - pad_x * 2.0f;
  const float card_w = (inner_w - gap * (kPresetCount - 1)) / kPresetCount;
  const float card_rounding = 8.0f * scale;

  for (int i = 0; i < kPresetCount; ++i) {
    const float cx = box_p0.x + pad_x + i * (card_w + gap);
    const float cy = box_p0.y + pad_top;
    ImGui::SetCursorScreenPos(ImVec2(cx, cy));
    ImGui::PushID(i);
    const bool pressed = NavButton("##preset_card", ImVec2(card_w, card_h));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool focused = ImGui::IsItemFocused();
    if (pressed)
      ApplyPerformancePreset(settings, kPresets[i].id);

    const bool is_active = active.has_value() && *active == kPresets[i].id;
    const ImVec2 cp0(cx, cy);
    const ImVec2 cp1(cx + card_w, cy + card_h);
    const ImVec4 fill = held ? kColBgActive : (hovered ? kColBgHover : kColBgCard);

    dl->AddRectFilled(cp0, cp1, ImGui::ColorConvertFloat4ToU32(fill), card_rounding);
    if (is_active) {
      dl->AddRect(cp0, cp1, ImGui::ColorConvertFloat4ToU32(kColAccent), card_rounding, 0,
                  2.0f * scale);
    } else {
      dl->AddRect(cp0, cp1,
                  ImGui::ColorConvertFloat4ToU32(hovered ? kColBorderHover : kColDivider),
                  card_rounding, 0, 1.0f);
    }
    if (focused && ImGui::GetIO().NavVisible)
      DrawFocusRing(dl, cp0, cp1, card_rounding, scale);

    const float text_x = cp0.x + 12.0f * scale;
    const float max_text_w = card_w - 22.0f * scale;
    const float title_size = ImGui::GetFontSize() * 0.94f;
    float desc_size = fonts.small_reg->LegacySize;
    const float raw_desc_w = CalcTextSize(fonts.small_reg, desc_size, kPresets[i].desc).x;
    if (raw_desc_w > max_text_w && raw_desc_w > 0.0f)
      desc_size = std::max(desc_size * (max_text_w / raw_desc_w), 9.5f);

    dl->PushClipRect(cp0, cp1, true);
    dl->AddText(fonts.semibold, title_size, ImVec2(text_x, cp0.y + 10.0f * scale),
                ImGui::ColorConvertFloat4ToU32(kColText), kPresets[i].title);
    dl->AddText(fonts.small_reg, desc_size, ImVec2(text_x, cp0.y + 30.0f * scale),
                ImGui::ColorConvertFloat4ToU32(kColTextMuted), kPresets[i].desc);
    dl->PopClipRect();

    ImGui::PopID();
  }

  ImGui::SetCursorScreenPos(ImVec2(box_p0.x, box_p1.y + 20.0f * scale));
  ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void DrawSectionHeader(const char *title, const char *eyebrow, const char *subtitle,
                       const UiFonts &fonts, float scale) {
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImDrawList *dl = ImGui::GetWindowDrawList();

  const float h_size = fonts.heading->LegacySize;
  const ImVec2 title_sz = CalcTextSize(fonts.heading, h_size, title);
  dl->AddText(fonts.heading, h_size, p, ImGui::ColorConvertFloat4ToU32(kColText), title);

  const float e_size = fonts.small_reg->LegacySize;
  const float e_tracking = 1.4f * scale;
  const float baseline_y = p.y + (title_sz.y * 0.80f) - (e_size * 0.80f);
  DrawTrackedText(dl, fonts.small_reg, e_size,
                  ImVec2(p.x + title_sz.x + 12.0f * scale, baseline_y),
                  ImGui::ColorConvertFloat4ToU32(kColTextDim), eyebrow, e_tracking);

  const float sub_y = p.y + title_sz.y + 6.0f * scale;
  const float sub_size = ImGui::GetFontSize() * 0.90f;
  dl->AddText(fonts.regular, sub_size, ImVec2(p.x, sub_y),
              ImGui::ColorConvertFloat4ToU32(kColTextMuted), subtitle);

  ImGui::SetCursorScreenPos(ImVec2(p.x, sub_y + sub_size + 14.0f * scale));
  DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
}

struct CaptureState {
  bool active = false;
  bool gamepad = false;  // waiting for a gamepad input (else a key)
  int action = 0;
  int slot = 0;
  Uint64 started_ms = 0;
};

struct ControlsUi {
  int view = 0;  // 0 keyboard, 1 gamepad
  CaptureState capture;
  bool pill_hovered = false;  // a binding pill or row is under the mouse this frame
};

void StartCapture(ControlsUi &ui, int action, int slot) {
  ui.capture.active = true;
  ui.capture.gamepad = ui.view == 1;
  ui.capture.action = action;
  ui.capture.slot = slot;
  ui.capture.started_ms = SDL_GetTicks();
}

bool DrawSegmentedSwitch(const char *id, const char *const (&labels)[2], int &selected,
                         const UiFonts &fonts, float scale) {
  const float seg_w = 124.0f * scale;
  const float h = 34.0f * scale;
  const float inset = 3.0f * scale;
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  ImDrawList *dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p0, ImVec2(p0.x + seg_w * 2.0f, p0.y + h),
                    ImGui::ColorConvertFloat4ToU32(kColBgCard), h * 0.5f);
  dl->AddRect(p0, ImVec2(p0.x + seg_w * 2.0f, p0.y + h),
              ImGui::ColorConvertFloat4ToU32(kColBorder), h * 0.5f, 0, 1.0f);

  bool changed = false;
  ImGui::PushID(id);
  for (int i = 0; i < 2; ++i) {
    const ImVec2 s0(p0.x + seg_w * i, p0.y);
    ImGui::SetCursorScreenPos(s0);
    ImGui::PushID(i);
    if (NavButton("##segment", ImVec2(seg_w, h)) && selected != i) {
      selected = i;
      changed = true;
    }
    const bool hovered = ImGui::IsItemHovered();
    const bool focused = ImGui::IsItemFocused();
    ImGui::PopID();

    const ImVec2 i0(s0.x + inset, s0.y + inset);
    const ImVec2 i1(s0.x + seg_w - inset, s0.y + h - inset);
    const float r = (h - inset * 2.0f) * 0.5f;
    const bool sel = selected == i;
    if (sel)
      dl->AddRectFilled(i0, i1, ImGui::ColorConvertFloat4ToU32(hovered ? kColAccentHover : kColAccent), r);
    else if (hovered)
      dl->AddRectFilled(i0, i1, IM_COL32(255, 255, 255, 14), r);
    if (focused && ImGui::GetIO().NavVisible)
      DrawFocusRing(dl, i0, i1, r, scale);
    ImFont *font = sel ? fonts.semibold : fonts.regular;
    const float fsz = ImGui::GetFontSize() * 0.92f;
    const ImVec2 tsz = CalcTextSize(font, fsz, labels[i]);
    dl->AddText(font, fsz, ImVec2(s0.x + (seg_w - tsz.x) * 0.5f, s0.y + (h - tsz.y) * 0.5f - 0.5f * scale),
                ImGui::ColorConvertFloat4ToU32(sel ? ImVec4(1, 1, 1, 1) : (hovered ? kColText : kColTextMuted)),
                labels[i]);
  }
  ImGui::PopID();
  ImGui::SetCursorScreenPos(p0);
  ImGui::Dummy(ImVec2(seg_w * 2.0f, h));
  return changed;
}

// One binding slot: a pill with the current binding, or the capture prompt.
bool DrawBindingPill(const char *id, const std::string &text, bool unset, bool capturing,
                     const char *capture_text, float w, bool *hovered_out, const UiFonts &fonts,
                     float scale) {
  const float h = 30.0f * scale;
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 p1(p0.x + w, p0.y + h);
  ImGui::PushID(id);
  const bool pressed = NavButton("##binding", ImVec2(w, h));
  ImGui::PopID();
  const bool hovered = ImGui::IsItemHovered();
  const bool held = ImGui::IsItemActive();
  const bool focused = ImGui::IsItemFocused();
  if (focused || held)
    g_enter_local = true;
  if (hovered && hovered_out)
    *hovered_out = true;

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float rounding = h * 0.5f;
  const ImVec4 fill = held ? kColBgActive : (hovered ? kColBgHover : kColBgCard);
  dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(fill), rounding);
  if (capturing)
    dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(kColAccentSoft), rounding);
  dl->AddRect(p0, p1,
              ImGui::ColorConvertFloat4ToU32(capturing ? kColAccent : (hovered ? kColBorderHover : kColBorder)),
              rounding, 0, capturing ? 1.5f * scale : 1.0f);
  if (focused && ImGui::GetIO().NavVisible)
    DrawFocusRing(dl, p0, p1, rounding, scale);

  const char *shown = capturing ? capture_text : text.c_str();
  const ImVec4 col = capturing ? kColAccentHover : (unset ? kColTextDim : kColText);
  ImFont *font = fonts.semibold;
  float fsz = ImGui::GetFontSize() * 0.92f;
  const float max_w = w - 20.0f * scale;
  const float raw_w = CalcTextSize(font, fsz, shown).x;
  if (raw_w > max_w && raw_w > 0.0f)
    fsz = std::max(fsz * (max_w / raw_w), 9.5f);
  const ImVec2 tsz = CalcTextSize(font, fsz, shown);
  dl->AddText(font, fsz, ImVec2(p0.x + (w - tsz.x) * 0.5f, p0.y + (h - tsz.y) * 0.5f - 0.5f * scale),
              ImGui::ColorConvertFloat4ToU32(col), shown);
  return pressed;
}

void DrawBindingRow(int index, ControlsUi &ui, const ControlBindings &controls, const UiFonts &fonts,
                    float scale, bool show_divider) {
  const PadAction action = static_cast<PadAction>(index);
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 row_pos = ImGui::GetCursorScreenPos();
  const float pill_w = 172.0f * scale;
  const float gap = 8.0f * scale;
  const float pill_h = 30.0f * scale;
  const float row_pad = 7.0f * scale;
  const float row_h = pill_h + row_pad * 2.0f;
  const float label_w = std::max(60.0f * scale, avail_w - pill_w * 2.0f - gap - 12.0f * scale);

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float fs = ImGui::GetFontSize();
  dl->AddText(fonts.semibold, fs, ImVec2(row_pos.x, row_pos.y + (row_h - fs) * 0.5f - 0.5f * scale),
              ImGui::ColorConvertFloat4ToU32(kColText), PadActionLabel(action));

  // Clicking the name rebinds the primary slot (mouse only: the pills are the nav stops).
  ImGui::SetCursorScreenPos(row_pos);
  ImGui::PushID(index);
  const bool label_clicked = ImGui::InvisibleButton("##row", ImVec2(label_w, row_h));  // no EnableNav: mouse only
  if (ImGui::IsItemHovered())
    ui.pill_hovered = true;
  if (label_clicked)
    StartCapture(ui, index, 0);

  for (int slot = 0; slot < kBindingSlots; ++slot) {
    ImGui::SetCursorScreenPos(ImVec2(row_pos.x + avail_w - pill_w * static_cast<float>(kBindingSlots - slot) -
                                         gap * static_cast<float>(kBindingSlots - 1 - slot),
                                     row_pos.y + row_pad));
    std::string text;
    bool unset;
    if (ui.view == 0) {
      const int code = controls.keys[static_cast<std::size_t>(index)][static_cast<std::size_t>(slot)];
      unset = code <= 0;
      text = unset ? "Not set" : KeyName(code);
    } else {
      const GamepadInput &input = controls.pad[static_cast<std::size_t>(index)][static_cast<std::size_t>(slot)];
      unset = input.IsNone();
      text = GamepadInputDisplayName(input);
    }
    const bool capturing = ui.capture.active && ui.capture.action == index && ui.capture.slot == slot;
    if (DrawBindingPill(slot == 0 ? "primary" : "secondary", text, unset, capturing,
                        ui.view == 0 ? "Press a key…" : "Press a button…", pill_w,
                        &ui.pill_hovered, fonts, scale))
      StartCapture(ui, index, slot);
  }
  ImGui::PopID();

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x, row_pos.y + row_h));
  if (show_divider)
    DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
  else
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void DrawPortCards(const std::vector<std::pair<SDL_JoystickID, SDL_Gamepad *>> &pads,
                   const UiFonts &fonts, float s) {
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const float card_h = 56.0f * s;
  const float card_rounding = 10.0f * s;

  for (int port = 0; port < 4; ++port) {
    const ImVec2 cp0 = ImGui::GetCursorScreenPos();
    const ImVec2 cp1(cp0.x + avail_w, cp0.y + card_h);
    dl->AddRectFilled(cp0, cp1, ImGui::ColorConvertFloat4ToU32(kColBgCard), card_rounding);
    dl->AddRect(cp0, cp1, ImGui::ColorConvertFloat4ToU32(kColDivider), card_rounding, 0, 1.0f);

    char port_label[16];
    std::snprintf(port_label, sizeof(port_label), "Port %d", port + 1);
    const float mid_y = cp0.y + card_h * 0.5f;
    const float psize = ImGui::GetFontSize();
    const ImVec2 pt_sz = CalcTextSize(fonts.semibold, psize, port_label);
    dl->AddText(fonts.semibold, psize, ImVec2(cp0.x + 18.0f * s, mid_y - pt_sz.y * 0.5f),
                ImGui::ColorConvertFloat4ToU32(kColText), port_label);

    const char *device_text = "Not Connected";
    const char *status_text = "";
    ImVec4 device_col = kColTextMuted;
    ImVec4 status_col = kColTextMuted;
    if (port < static_cast<int>(pads.size())) {
      const char *name = SDL_GetGamepadName(pads[static_cast<std::size_t>(port)].second);
      device_text = (name && *name) ? name : "Gamepad";
      device_col = kColText;
      status_text = "Connected";
      status_col = kColGreen;
    } else if (port == 0 && pads.empty()) {
      device_text = "Keyboard (fallback when no gamepad is connected)";
      device_col = kColText;
      status_text = "Keyboard";
      status_col = kColAccentHover;
    }

    const ImVec2 dt_sz = CalcTextSize(fonts.regular, psize, device_text);
    dl->AddText(fonts.regular, psize, ImVec2(cp0.x + 104.0f * s, mid_y - dt_sz.y * 0.5f),
                ImGui::ColorConvertFloat4ToU32(device_col), device_text);
    if (*status_text) {
      const float ssize = ImGui::GetFontSize() * 0.90f;
      const ImVec2 st_sz = CalcTextSize(fonts.semibold, ssize, status_text);
      dl->AddText(fonts.semibold, ssize,
                  ImVec2(cp1.x - 18.0f * s - st_sz.x, mid_y - st_sz.y * 0.5f),
                  ImGui::ColorConvertFloat4ToU32(status_col), status_text);
    }

    ImGui::SetCursorScreenPos(ImVec2(cp0.x, cp1.y + 10.0f * s));
  }
}

// Returns true when the bindings changed.
bool DrawControlsTab(ControlBindings &controls, ControlsUi &ui,
                     const std::vector<std::pair<SDL_JoystickID, SDL_Gamepad *>> &pads,
                     const UiFonts &fonts, float s) {
  bool changed = false;
  DrawSectionHeader("Controls", TabEyebrow(Tab::Controls),
                    "Connected gamepads are assigned to GameCube ports 1-4. Rebind the keyboard or gamepad below.",
                    fonts, s);
  DrawPortCards(pads, fonts, s);
  ImGui::Dummy(ImVec2(0.0f, 8.0f * s));

  ui.pill_hovered = false;
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 bar = ImGui::GetCursorScreenPos();
  static constexpr const char *kViews[2] = {"Keyboard", "Gamepad"};
  const char *const (&views)[2] = kViews;
  if (DrawSegmentedSwitch("view", views, ui.view, fonts, s))
    ui.capture.active = false;

  const float btn_h = 34.0f * s;
  const float reset_w = 148.0f * s;
  ImGui::SetCursorScreenPos(ImVec2(bar.x + avail_w - reset_w, bar.y));
  if (DrawPillButton("Reset controls", ImVec2(reset_w, btn_h), false, fonts, s)) {
    if (ui.view == 0)
      ResetKeyboardBindings(controls);
    else
      ResetGamepadBindings(controls);
    ui.capture.active = false;
    changed = true;
  }
  ImGui::SetCursorScreenPos(ImVec2(bar.x, bar.y + btn_h + 12.0f * s));

  // Hint and column titles.
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const char *hint = ui.view == 0
      ? "Click a binding, or press Enter on it, then press the new key. Esc cancels, Delete clears. F10, F11 and F12 stay "
        "reserved for the overlay, fullscreen and screenshots."
      : "Click a binding, or press A on it, then press a button or move a stick or trigger. Esc cancels (so does waiting "
        "10 seconds), Delete clears. The layout applies to every connected gamepad.";
  const float help_sz = ImGui::GetFontSize() * 0.88f;
  const ImVec2 hint_pos = ImGui::GetCursorScreenPos();
  const ImVec2 hint_sz = fonts.regular->CalcTextSizeA(help_sz, avail_w, avail_w, hint);
  dl->AddText(fonts.regular, help_sz, hint_pos, ImGui::ColorConvertFloat4ToU32(kColTextMuted), hint, nullptr, avail_w);
  ImGui::SetCursorScreenPos(ImVec2(hint_pos.x, hint_pos.y + hint_sz.y + 14.0f * s));

  const float pill_w = 172.0f * s;
  const float gap = 8.0f * s;
  const ImVec2 head = ImGui::GetCursorScreenPos();
  const float e_size = fonts.small_reg->LegacySize;
  const ImU32 dim = ImGui::ColorConvertFloat4ToU32(kColTextDim);
  DrawTrackedText(dl, fonts.small_reg, e_size, ImVec2(head.x, head.y), dim, "GAMECUBE", 1.4f * s);
  const char *titles[2] = {"PRIMARY", "SECONDARY"};
  for (int slot = 0; slot < 2; ++slot) {
    const float x = head.x + avail_w - pill_w * static_cast<float>(2 - slot) - gap * static_cast<float>(1 - slot);
    const float tw = MeasureTrackedText(fonts.small_reg, e_size, titles[slot], 1.4f * s);
    DrawTrackedText(dl, fonts.small_reg, e_size, ImVec2(x + (pill_w - tw) * 0.5f, head.y), dim, titles[slot], 1.4f * s);
  }
  ImGui::SetCursorScreenPos(ImVec2(head.x, head.y + e_size + 8.0f * s));
  ImGui::Dummy(ImVec2(0.0f, 0.0f));
  DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));

  const bool had_capture = ui.capture.active;
  const ControlBindings before = controls;
  for (int i = 0; i < kPadActionCount; ++i)
    DrawBindingRow(i, ui, controls, fonts, s, i + 1 < kPadActionCount || ui.view == 1);
  (void)had_capture;
  (void)before;

  if (ui.view == 1) {
    int percent = static_cast<int>(std::lround(controls.stick_deadzone * 100.0 / 32767.0));
    const int shown = percent;
    DrawVolumeRow("Stick Dead Zone",
                  "Ignores small stick movement around the center. The default is 12%; raise it if a worn stick drifts.",
                  "deadzone", percent, fonts, s, 7.0f * s, false, 40, 1);
    if (percent != shown) {
      controls.stick_deadzone = std::clamp(static_cast<int>(std::lround(percent * 327.67)), 0, kMaxStickDeadzone);
      changed = true;
    }
  }
  ImGui::Dummy(ImVec2(0.0f, 10.0f * s));

  // A click anywhere else leaves the capture.
  if (ui.capture.active && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ui.pill_hovered)
    ui.capture.active = false;
  return changed;
}

// ---------------------------------------------------------------------------------------
// Multiplayer tab
// ---------------------------------------------------------------------------------------

constexpr const char *kNetplayGuideUrl =
    "https://github.com/Vyzroh/mp7-recomp/blob/main/docs/NETPLAY.md";

bool OpenLocalGuideFile() {
  namespace fs = std::filesystem;
  std::error_code ec;
  std::vector<fs::path> candidates;
  if (const char *base = SDL_GetBasePath()) {
    const fs::path base_dir(base);
    candidates.push_back(base_dir / "NETPLAY.md");
    candidates.push_back(base_dir / "docs" / "NETPLAY.md");
  }
  candidates.push_back(fs::current_path(ec) / "NETPLAY.md");
  candidates.push_back(fs::current_path(ec) / "docs" / "NETPLAY.md");
  for (const fs::path &p : candidates) {
    if (fs::is_regular_file(p, ec)) {
      std::string url = "file:///" + p.generic_string();
      // Ensure spaces work in file:// URLs.
      std::string encoded;
      encoded.reserve(url.size() + 8);
      for (char ch : url) {
        if (ch == ' ')
          encoded += "%20";
        else
          encoded += ch;
      }
      if (SDL_OpenURL(encoded.c_str()))
        return true;
    }
  }
  return false;
}

void OpenNetplayGuide() {
  if (!SDL_OpenURL(kNetplayGuideUrl))
    OpenLocalGuideFile();
}

struct NetplayUi {
  char nickname[40] = {};
  char port[8] = {};
  char address[130] = {};
  std::vector<LocalAddress> local_addrs;
  bool has_tailscale = false;
  bool host_addr_active = false;
  Uint64 copied_until_ms = 0;
  bool demo_copied = false;
};

bool ParsePortText(const char *text, int *port) {
  std::string_view sv(text);
  if (sv.empty() || sv.size() > 5)
    return false;
  int value = 0;
  for (char c : sv) {
    if (c < '0' || c > '9')
      return false;
    value = value * 10 + (c - '0');
  }
  if (value < 1 || value > 65535)
    return false;
  *port = value;
  return true;
}

// A pill-shaped text field in the window's style. Returns true when Enter was pressed in it.
bool DrawPillInput(const char *id, char *buffer, std::size_t size, float width, const char *hint,
                   ImGuiInputTextFlags flags, float scale) {
  const float h = 32.0f * scale;
  const float fs = ImGui::GetFontSize();
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(16.0f * scale, std::max(0.0f, (h - fs) * 0.5f)));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, h * 0.5f);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, kColBgCard);
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, kColBgHover);
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, kColBgActive);
  ImGui::PushStyleColor(ImGuiCol_Border, kColBorder);
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, kColTextDim);
  ImGui::SetNextItemWidth(width);
  const bool entered = ImGui::InputTextWithHint(id, hint, buffer, size,
                                                flags | ImGuiInputTextFlags_EnterReturnsTrue);
  const bool active = ImGui::IsItemActive();
  const bool focused = ImGui::IsItemFocused();
  if (active || focused)
    g_enter_local = true;
  const ImVec2 p0 = ImGui::GetItemRectMin();
  const ImVec2 p1 = ImGui::GetItemRectMax();
  ImGui::PopStyleColor(5);
  ImGui::PopStyleVar(3);
  ImDrawList *dl = ImGui::GetWindowDrawList();
  if (active)
    dl->AddRect(p0, p1, ImGui::ColorConvertFloat4ToU32(kColAccent), h * 0.5f, 0, 1.5f * scale);
  else if (focused && ImGui::GetIO().NavVisible)
    DrawFocusRing(dl, p0, p1, h * 0.5f, scale);
  return entered;
}

void DrawTextFieldRow(const char *label, const char *help, const char *id, char *buffer,
                      std::size_t size, float field_w, const char *hint, ImGuiInputTextFlags flags,
                      const UiFonts &fonts, float scale, float row_pad_y, bool show_divider) {
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const ImVec2 row_pos = ImGui::GetCursorScreenPos();
  const float field_h = 32.0f * scale;
  const float left_max_w = std::max(140.0f * scale, avail_w - field_w - 28.0f * scale);

  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float title_sz = ImGui::GetFontSize();
  const float help_sz = ImGui::GetFontSize() * 0.88f;
  const ImVec2 help_rect = fonts.regular->CalcTextSizeA(help_sz, left_max_w, left_max_w, help);
  const float text_gap = 4.0f * scale;
  const float text_block_h = title_sz + text_gap + help_rect.y;
  const float row_h = std::max(text_block_h, field_h) + row_pad_y * 2.0f;
  const float text_top = row_pos.y + (row_h - text_block_h) * 0.5f;
  dl->AddText(fonts.semibold, title_sz, ImVec2(row_pos.x, text_top),
              ImGui::ColorConvertFloat4ToU32(kColText), label);
  dl->AddText(fonts.regular, help_sz, ImVec2(row_pos.x, text_top + title_sz + text_gap),
              ImGui::ColorConvertFloat4ToU32(kColTextMuted), help, nullptr, left_max_w);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x + avail_w - field_w, row_pos.y + (row_h - field_h) * 0.5f));
  DrawPillInput(id, buffer, size, field_w, hint, flags, scale);

  ImGui::SetCursorScreenPos(ImVec2(row_pos.x, row_pos.y + row_h));
  if (show_divider)
    DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
  else
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
}

void AutoAssignPartySeats(party::Seats &seats,
                          const std::vector<std::pair<SDL_JoystickID, SDL_Gamepad *>> &all_pads) {
  for (const auto &[id, pad] : all_pads) {
    if (!pad || seats.Find(id) >= 0)
      continue;
    const int empty = seats.FirstEmpty();
    if (empty < 0)
      break;
    seats.Assign(empty, id);
  }
}

std::string PartyPadName(party::Device dev,
                         const std::vector<std::pair<SDL_JoystickID, SDL_Gamepad *>> &all_pads) {
  if (dev == 0)
    return "Empty";
  for (const auto &[id, pad] : all_pads) {
    if (id == static_cast<SDL_JoystickID>(dev) && pad) {
      const char *raw = SDL_GetGamepadName(pad);
      std::string name = (raw && *raw) ? raw : "Gamepad";
      if (name.size() > 28)
        name = name.substr(0, 25) + "...";
      return name;
    }
  }
  return "Empty";
}

void DrawPartySeatGrid(party::Seats &party_seats, int &selected_seat,
                       const std::vector<std::pair<SDL_JoystickID, SDL_Gamepad *>> &all_pads,
                       const UiFonts &fonts, float s) {
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const float help_sz = ImGui::GetFontSize() * 0.88f;

  // Header row: title on left, "N/8 assigned · M detected" on right.
  const ImVec2 head_pos = ImGui::GetCursorScreenPos();
  dl->AddText(fonts.semibold, ImGui::GetFontSize(), head_pos,
              ImGui::ColorConvertFloat4ToU32(kColText), "Teams & Controllers");
  char status_buf[96];
  std::snprintf(status_buf, sizeof(status_buf), "%d/8 assigned \xC2\xB7 %zu detected",
                party_seats.Count(), all_pads.size());
  const ImVec2 st_sz = CalcTextSize(fonts.semibold, help_sz, status_buf);
  dl->AddText(fonts.semibold, help_sz,
              ImVec2(head_pos.x + avail_w - st_sz.x,
                     head_pos.y + (ImGui::GetFontSize() - st_sz.y) * 0.5f),
              ImGui::ColorConvertFloat4ToU32(kColTextMuted), status_buf);
  ImGui::SetCursorScreenPos(ImVec2(head_pos.x, head_pos.y + ImGui::GetFontSize() + 10.0f * s));

  // 4-row x 2-column seat grid.
  const float col_gap = 12.0f * s;
  const float row_gap = 8.0f * s;
  const float card_w = (avail_w - col_gap) * 0.5f;
  const float card_h = 54.0f * s;
  const float rounding = 8.0f * s;
  const ImVec2 grid_origin = ImGui::GetCursorScreenPos();

  for (int seat = 0; seat < party::kSeats; ++seat) {
    const int team = seat / 2;
    const int side = seat % 2;
    const ImVec2 cp0(grid_origin.x + side * (card_w + col_gap),
                     grid_origin.y + team * (card_h + row_gap));
    const ImVec2 cp1(cp0.x + card_w, cp0.y + card_h);

    ImGui::SetCursorScreenPos(cp0);
    ImGui::PushID(seat);
    const bool pressed = NavButton("##party_seat", ImVec2(card_w, card_h));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool focused = ImGui::IsItemFocused();
    ImGui::PopID();
    if (pressed)
      selected_seat = seat;

    const bool is_selected = (seat == selected_seat);
    const party::Device dev = party_seats.id[static_cast<std::size_t>(seat)];
    const ImVec4 fill = held ? kColBgActive
        : is_selected ? kColAccentSoft
        : hovered ? kColBgHover
        : kColBgCard;
    const ImVec4 border = is_selected ? kColAccent
        : hovered ? kColBorderHover
        : (dev != 0 ? kColGreen : kColDivider);

    dl->AddRectFilled(cp0, cp1, ImGui::ColorConvertFloat4ToU32(fill), rounding);
    dl->AddRect(cp0, cp1, ImGui::ColorConvertFloat4ToU32(border), rounding, 0,
                is_selected ? 1.8f * s : 1.0f);
    if (focused && ImGui::GetIO().NavVisible)
      DrawFocusRing(dl, cp0, cp1, rounding, s);

    char seat_label[48];
    std::snprintf(seat_label, sizeof(seat_label), "Team %d \xC2\xB7 Player %d", team + 1,
                  side + 1);
    dl->PushClipRect(cp0, cp1, true);
    dl->AddText(fonts.semibold, ImGui::GetFontSize() * 0.90f,
                ImVec2(cp0.x + 12.0f * s, cp0.y + 8.0f * s),
                ImGui::ColorConvertFloat4ToU32(is_selected ? kColText : kColTextMuted),
                seat_label);

    const std::string pad_name = PartyPadName(dev, all_pads);
    dl->AddText(dev != 0 ? fonts.semibold : fonts.regular, ImGui::GetFontSize() * 0.92f,
                ImVec2(cp0.x + 12.0f * s, cp0.y + 28.0f * s),
                ImGui::ColorConvertFloat4ToU32(dev != 0 ? kColText : kColTextDim),
                pad_name.c_str());
    dl->PopClipRect();
  }

  const float grid_bottom = grid_origin.y + 4 * card_h + 3 * row_gap;
  ImGui::SetCursorScreenPos(ImVec2(grid_origin.x, grid_bottom + 10.0f * s));

  // Action buttons: Auto-Assign and Clear.
  const float btn_h = 32.0f * s;
  const float auto_w = 122.0f * s;
  const float clear_w = 82.0f * s;
  if (DrawPillButton("Auto-Assign", ImVec2(auto_w, btn_h), false, fonts, s))
    AutoAssignPartySeats(party_seats, all_pads);
  ImGui::SetCursorScreenPos(ImVec2(grid_origin.x + auto_w + 10.0f * s, grid_bottom + 10.0f * s));
  if (DrawPillButton("Clear", ImVec2(clear_w, btn_h), false, fonts, s))
    party_seats.Clear();

  const ImVec2 hint_pos(grid_origin.x, grid_bottom + 10.0f * s + btn_h + 8.0f * s);
  const char *hint =
      "Everyone uses their own left stick and L/R triggers. Press Back/Select for full menu control (F9 resets).";
  dl->AddText(fonts.regular, help_sz, hint_pos,
              ImGui::ColorConvertFloat4ToU32(kColTextMuted), hint, nullptr, avail_w);
  ImGui::SetCursorScreenPos(ImVec2(grid_origin.x, hint_pos.y + help_sz + 12.0f * s));
  DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
}

// Returns 1 for Host, 2 for Join, else 0. Edits `settings` (the input buffer), `ui`, and party seats.
int DrawMultiplayerTab(SettingsValues &settings, NetplayUi &ui, party::Seats &party_seats,
                       int &selected_seat,
                       const std::vector<std::pair<SDL_JoystickID, SDL_Gamepad *>> &all_pads,
                       const std::string &version, const UiFonts &fonts, float s,
                       float row_pad_y) {
  int request = 0;
  DrawSectionHeader("Multiplayer", TabEyebrow(Tab::Multiplayer),
                    "Play 8-player modes with up to 8 controllers, or play online with 2 to 4 PCs.",
                    fonts, s);

  const bool prev_8p = settings.eight_controller_mode;
  DrawToggleRow("8-Player Separate Controllers",
                "Give each player their own controller in 8-player modes (no sharing controllers).",
                "eight_controller_mode", settings.eight_controller_mode, fonts, s, row_pad_y,
                !settings.eight_controller_mode);
  if (!prev_8p && settings.eight_controller_mode)
    AutoAssignPartySeats(party_seats, all_pads);
  if (settings.eight_controller_mode) {
    ImGui::Dummy(ImVec2(0.0f, 8.0f * s));
    DrawPartySeatGrid(party_seats, selected_seat, all_pads, fonts, s);
  }

  DrawTextFieldRow("Nickname", "The name the other players see (up to 30 characters).",
                   "##nickname", ui.nickname, sizeof(ui.nickname), 260.0f * s, "Player",
                   ImGuiInputTextFlags_None, fonts, s, row_pad_y, true);

  // The pill dropdown knows only its list; a value from config.ini that isn't in it (3 or
  // 12 frames) is shown as itself.
  const bool known = std::any_of(std::begin(kNetBufferChoices), std::end(kNetBufferChoices),
                                 [&](const ChoiceItem &c) { return settings.netplay_buffer == c.value; });
  const char *buffer_help = "Frames of input delay for netplay. Auto picks it from the connections; raise it if the game stutters. The largest value any player sets counts.";
  if (known) {
    DrawChoiceRow("Input Buffer", buffer_help, "net_buffer", kNetBufferChoices, settings.netplay_buffer,
                  fonts, s, row_pad_y, true);
  } else {
    const std::string custom_val = settings.netplay_buffer;
    const std::string custom_label = custom_val + " frames";
    ChoiceItem custom[6] = {kNetBufferChoices[0], kNetBufferChoices[1], kNetBufferChoices[2],
                            kNetBufferChoices[3], kNetBufferChoices[4],
                            {custom_val.c_str(), custom_label.c_str()}};
    DrawChoiceRow("Input Buffer", buffer_help, "net_buffer", custom, settings.netplay_buffer, fonts, s,
                  row_pad_y, true);
  }

  DrawTextFieldRow("Port", "TCP port the host listens on and the others connect to (default 2626).",
                   "##port", ui.port, sizeof(ui.port), 110.0f * s, "2626",
                   ImGuiInputTextFlags_CharsDecimal, fonts, s, row_pad_y, false);
  ImGui::Dummy(ImVec2(0.0f, 14.0f * s));

  // Two cards side by side.
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const float gap = 14.0f * s;
  const float card_w = (avail_w - gap) * 0.5f;
  const float addr_rows = static_cast<float>(std::max<std::size_t>(1, ui.local_addrs.size()));
  const float card_h = std::max(212.0f * s, (172.0f + addr_rows * 24.0f) * s);
  const float pad = 18.0f * s;
  const float rounding = 10.0f * s;
  const float title_sz = ImGui::GetFontSize() * 1.05f;
  const float help_sz = ImGui::GetFontSize() * 0.88f;
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const float btn_h = 38.0f * s;
  const float primary_btn_w = 112.0f * s;
  const float secondary_btn_w = 122.0f * s;
  const float btn_gap = 10.0f * s;

  int port_value = settings.netplay_port;
  ParsePortText(ui.port, &port_value);

  const Uint64 now_ms = SDL_GetTicks();
  const bool show_copied = ui.demo_copied || (ui.copied_until_ms > now_ms);

  for (int card = 0; card < 2; ++card) {
    const ImVec2 p0(origin.x + (card_w + gap) * static_cast<float>(card), origin.y);
    const ImVec2 p1(p0.x + card_w, p0.y + card_h);
    dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(kColBgCard), rounding);
    dl->AddRect(p0, p1, ImGui::ColorConvertFloat4ToU32(kColDivider), rounding, 0, 1.0f);
    const float inner_w = card_w - pad * 2.0f;

    dl->AddText(fonts.semibold, title_sz, ImVec2(p0.x + pad, p0.y + 16.0f * s),
                ImGui::ColorConvertFloat4ToU32(kColText), card == 0 ? "Host a party" : "Join a party");

    char text[160];
    if (card == 0)
      std::snprintf(text, sizeof(text),
                    "Others join with your IP address. Use Tailscale, or forward TCP port %d for internet play.",
                    port_value);
    else
      std::snprintf(text, sizeof(text),
                    "Type the host's IP address, or paste a whole invite message below.");
    const ImVec2 text_pos(p0.x + pad, p0.y + 16.0f * s + title_sz + 8.0f * s);
    const ImVec2 text_sz = fonts.regular->CalcTextSizeA(help_sz, inner_w, inner_w, text);
    dl->AddText(fonts.regular, help_sz, text_pos, ImGui::ColorConvertFloat4ToU32(kColTextMuted), text,
                nullptr, inner_w);
    const float below_text = text_pos.y + text_sz.y + 12.0f * s;

    if (card == 0) {
      dl->AddText(fonts.small_reg, fonts.small_reg->LegacySize, ImVec2(p0.x + pad, below_text),
                  ImGui::ColorConvertFloat4ToU32(kColTextDim), "THIS PC");
      float row_y = below_text + fonts.small_reg->LegacySize + 6.0f * s;
      if (ui.local_addrs.empty()) {
        dl->AddText(fonts.semibold, ImGui::GetFontSize(), ImVec2(p0.x + pad, row_y),
                    ImGui::ColorConvertFloat4ToU32(kColTextDim), "No network address found", nullptr, inner_w);
      } else {
        for (const LocalAddress &addr : ui.local_addrs) {
          const ImVec2 ip_sz = CalcTextSize(fonts.semibold, ImGui::GetFontSize(), addr.ip.c_str());
          dl->AddText(fonts.semibold, ImGui::GetFontSize(), ImVec2(p0.x + pad, row_y),
                      ImGui::ColorConvertFloat4ToU32(kColText), addr.ip.c_str());
          if (!addr.label.empty()) {
            const float lbl_fs = fonts.small_reg->LegacySize;
            const ImVec2 lbl_sz = CalcTextSize(fonts.small_reg, lbl_fs, addr.label.c_str());
            const float pill_px = 7.0f * s;
            const float pill_py = 2.0f * s;
            const ImVec2 lp0(p0.x + pad + ip_sz.x + 10.0f * s,
                             row_y + (ip_sz.y - lbl_sz.y) * 0.5f - pill_py);
            const ImVec2 lp1(lp0.x + lbl_sz.x + pill_px * 2.0f, lp0.y + lbl_sz.y + pill_py * 2.0f);
            dl->AddRectFilled(lp0, lp1, ImGui::ColorConvertFloat4ToU32(kColBgHover),
                              (lp1.y - lp0.y) * 0.5f);
            dl->AddText(fonts.small_reg, lbl_fs, ImVec2(lp0.x + pill_px, lp0.y + pill_py),
                        ImGui::ColorConvertFloat4ToU32(kColTextMuted), addr.label.c_str());
          }
          row_y += 24.0f * s;
        }
      }
    } else {
      ImGui::SetCursorScreenPos(ImVec2(p0.x + pad, below_text));
      if (DrawPillInput("##host_address", ui.address, sizeof(ui.address), inner_w,
                        "Host address or paste invite", ImGuiInputTextFlags_None, s))
        request = 2;
      ui.host_addr_active = ImGui::IsItemActive();
    }

    ImGui::SetCursorScreenPos(ImVec2(p0.x + pad, p1.y - pad - btn_h));
    const bool pressed =
        DrawPillButton(card == 0 ? "Host" : "Join", ImVec2(primary_btn_w, btn_h), true, fonts, s);
    if (ImGui::IsItemFocused() || ImGui::IsItemActive())
      g_enter_local = true;
    if (pressed)
      request = card == 0 ? 1 : 2;

    ImGui::SetCursorScreenPos(ImVec2(p0.x + pad + primary_btn_w + btn_gap, p1.y - pad - btn_h));
    if (card == 0) {
      if (DrawPillButton(show_copied ? "Copied!" : "Copy invite", ImVec2(secondary_btn_w, btn_h),
                         false, fonts, s)) {
        const std::string invite = FormatNetplayInvite(ui.local_addrs, port_value, version);
        SDL_SetClipboardText(invite.c_str());
        ui.copied_until_ms = now_ms + 2500;
      }
    } else {
      if (DrawPillButton("Paste invite", ImVec2(secondary_btn_w, btn_h), false, fonts, s)) {
        if (char *clip = SDL_GetClipboardText()) {
          if (const auto extracted = ExtractInviteAddress(clip, ui.has_tailscale, port_value))
            std::snprintf(ui.address, sizeof(ui.address), "%s", extracted->c_str());
          SDL_free(clip);
        }
      }
    }
    if (ImGui::IsItemFocused() || ImGui::IsItemActive())
      g_enter_local = true;
  }

  ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + card_h + 16.0f * s));
  const float guide_btn_w = 152.0f * s;
  const float guide_btn_h = 34.0f * s;
  const float note_max_w = std::max(140.0f * s, avail_w - guide_btn_w - 20.0f * s);
  const char *note =
      "All players need the same release, game copy and cheat codes. Widescreen is turned off during netplay.";
  const ImVec2 note_pos = ImGui::GetCursorScreenPos();
  const ImVec2 note_sz = fonts.regular->CalcTextSizeA(help_sz, note_max_w, note_max_w, note);
  const float footer_row_h = std::max(note_sz.y, guide_btn_h);
  dl->AddText(fonts.regular, help_sz,
              ImVec2(note_pos.x, note_pos.y + (footer_row_h - note_sz.y) * 0.5f),
              ImGui::ColorConvertFloat4ToU32(kColTextMuted), note, nullptr, note_max_w);

  ImGui::SetCursorScreenPos(ImVec2(origin.x + avail_w - guide_btn_w,
                                   note_pos.y + (footer_row_h - guide_btn_h) * 0.5f));
  if (DrawPillButton("Open setup guide", ImVec2(guide_btn_w, guide_btn_h), false, fonts, s))
    OpenNetplayGuide();
  if (ImGui::IsItemFocused() || ImGui::IsItemActive())
    g_enter_local = true;

  ImGui::SetCursorScreenPos(ImVec2(note_pos.x, note_pos.y + footer_row_h + 10.0f * s));
  ImGui::Dummy(ImVec2(0.0f, 0.0f));
  return request;
}

// The project logo, `width` pixels wide. Halving first keeps the small size smooth. Null when
// the picture can't be used: the sidebar then shows the title as text.
SDL_Texture *LoadLogo(SDL_Renderer *renderer, int width) {
  SDL_Surface *surface = SDL_LoadPNG_IO(SDL_IOFromConstMem(kLogoPng, sizeof(kLogoPng)), true);
  while (surface && surface->w != width) {
    const int w = surface->w >= width * 2 ? surface->w / 2 : width;
    const int h = std::max(1, (surface->h * w + surface->w / 2) / surface->w);
    SDL_Surface *scaled = SDL_ScaleSurface(surface, w, h, SDL_SCALEMODE_LINEAR);
    SDL_DestroySurface(surface);
    surface = scaled;
  }
  SDL_Texture *texture = surface ? SDL_CreateTextureFromSurface(renderer, surface) : nullptr;
  SDL_DestroySurface(surface);
  if (!texture)
    std::fprintf(stderr, "[settings] logo: %s\n", SDL_GetError());
  return texture;
}

bool SaveRendererScreenshot(SDL_Renderer *renderer, const std::filesystem::path &path) {
  SDL_Surface *surface = SDL_RenderReadPixels(renderer, nullptr);
  if (!surface) {
    std::fprintf(stderr, "[settings] SDL_RenderReadPixels failed: %s\n", SDL_GetError());
    return false;
  }
  std::error_code ec;
  if (path.has_parent_path())
    std::filesystem::create_directories(path.parent_path(), ec);
  const bool ok = SDL_SaveBMP(surface, path.string().c_str());
  if (!ok)
    std::fprintf(stderr, "[settings] SDL_SaveBMP(%s) failed: %s\n", path.string().c_str(),
                 SDL_GetError());
  SDL_DestroySurface(surface);
  return ok;
}

UiFonts LoadFonts(ImGuiIO &io) {
  UiFonts f;
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path reg_path = "C:/Windows/Fonts/segoeui.ttf";
  const fs::path semi_path = "C:/Windows/Fonts/seguisb.ttf";
  const fs::path bold_path = "C:/Windows/Fonts/segoeuib.ttf";

  if (fs::is_regular_file(reg_path, ec)) {
    f.regular = io.Fonts->AddFontFromFileTTF(reg_path.string().c_str(), 15.0f);
    f.small_reg = io.Fonts->AddFontFromFileTTF(reg_path.string().c_str(), 12.0f);
  }
  if (fs::is_regular_file(semi_path, ec)) {
    f.semibold = io.Fonts->AddFontFromFileTTF(semi_path.string().c_str(), 15.0f);
    f.small_semi = io.Fonts->AddFontFromFileTTF(semi_path.string().c_str(), 12.5f);
  }
  if (fs::is_regular_file(bold_path, ec)) {
    f.bold = io.Fonts->AddFontFromFileTTF(bold_path.string().c_str(), 15.0f);
    f.brand = io.Fonts->AddFontFromFileTTF(bold_path.string().c_str(), 18.5f);
    f.heading = io.Fonts->AddFontFromFileTTF(bold_path.string().c_str(), 28.0f);
  }

  if (!f.regular)
    f.regular = io.Fonts->AddFontDefault();
  if (!f.semibold)
    f.semibold = f.bold ? f.bold : f.regular;
  if (!f.bold)
    f.bold = f.semibold;
  if (!f.brand)
    f.brand = f.bold;
  if (!f.heading)
    f.heading = f.brand;
  if (!f.small_reg)
    f.small_reg = f.regular;
  if (!f.small_semi)
    f.small_semi = f.semibold;
  return f;
}

}  // namespace

// For the netplay lobby (settings_widgets.hpp).
namespace ui {
void ApplyStyle(float scale) { gp7::ApplyStyle(scale); }
UiFonts LoadFonts(ImGuiIO &io) { return gp7::LoadFonts(io); }
void SectionHeader(const char *title, const char *eyebrow, const char *subtitle, const UiFonts &fonts, float scale) {
  DrawSectionHeader(title, eyebrow, subtitle, fonts, scale);
}
bool PillButton(const char *label, ImVec2 size, bool primary, const UiFonts &fonts, float scale) {
  return DrawPillButton(label, size, primary, fonts, scale);
}
bool PillInput(const char *id, char *buffer, std::size_t size, float width, const char *hint, float scale) {
  return DrawPillInput(id, buffer, size, width, hint, ImGuiInputTextFlags_None, scale);
}
bool SaveScreenshot(SDL_Renderer *renderer, const std::filesystem::path &path) {
  return SaveRendererScreenshot(renderer, path);
}
SDL_Texture *LoadLogo(SDL_Renderer *renderer, int width) {
  return gp7::LoadLogo(renderer, width);
}
void DrawFocusRing(ImDrawList *dl, ImVec2 p0, ImVec2 p1, float rounding, float scale) {
  gp7::DrawFocusRing(dl, p0, p1, rounding, scale);
}
}  // namespace ui

// Leaves room for the title bar and the taskbar on small screens; the tab scrolls there.
static int FitWindowHeight(int wanted) {
  SDL_Rect area{};
  if (!SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &area))
    return wanted;
  return std::min(wanted, std::max(520, area.h - 48));
}

SettingsResult RunSettingsScreen(const std::filesystem::path &user_dir,
                                 const SettingsScreenOptions &options) {
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    std::fprintf(stderr, "[settings] SDL_InitSubSystem failed: %s\n", SDL_GetError());
    return SettingsResult::Error;
  }

  float display_scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
  if (display_scale <= 0.0f)
    display_scale = 1.0f;

  constexpr int kBaseWidth = 1200;
  constexpr int kBaseHeight = 830;  // the whole Display tab without scrolling
  const int win_w = (options.window_width > 0)
      ? options.window_width
      : static_cast<int>(kBaseWidth * display_scale);
  const int win_h = (options.window_height > 0)
      ? options.window_height
      : FitWindowHeight(static_cast<int>(kBaseHeight * display_scale));

  SDL_Window *window = SDL_CreateWindow(
      "Mario Party 7 Recompiled — Settings", win_w, win_h,
      SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  if (!window) {
    std::fprintf(stderr, "[settings] SDL_CreateWindow failed: %s\n", SDL_GetError());
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    return SettingsResult::Error;
  }
  SDL_SetWindowMinimumSize(window, static_cast<int>(820 * display_scale),
                           static_cast<int>(520 * display_scale));
  SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

  SDL_Renderer *renderer = SDL_CreateRenderer(window, nullptr);
  if (!renderer) {
    std::fprintf(stderr, "[settings] SDL_CreateRenderer failed: %s\n", SDL_GetError());
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    return SettingsResult::Error;
  }
  SDL_SetRenderVSync(renderer, 1);
  SDL_Texture *logo = LoadLogo(renderer, static_cast<int>(188.0f * display_scale));

  std::vector<std::pair<SDL_JoystickID, SDL_Gamepad *>> all_pads;
  {
    int count = 0;
    if (SDL_JoystickID *ids = SDL_GetGamepads(&count)) {
      for (int i = 0; i < count; ++i) {
        if (SDL_Gamepad *pad = SDL_OpenGamepad(ids[i]))
          all_pads.emplace_back(ids[i], pad);
      }
      SDL_free(ids);
    }
  }

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  io.IniFilename = nullptr;

  ApplyStyle(display_scale);
  const UiFonts fonts = LoadFonts(io);

  const bool sdl_init_ok = ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
  const bool renderer_init_ok = sdl_init_ok && ImGui_ImplSDLRenderer3_Init(renderer);
  if (!sdl_init_ok || !renderer_init_ok) {
    std::fprintf(stderr, "[settings] ImGui backend init failed\n");
    if (renderer_init_ok)
      ImGui_ImplSDLRenderer3_Shutdown();
    if (sdl_init_ok)
      ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    for (auto &[id, pad] : all_pads)
      SDL_CloseGamepad(pad);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    return SettingsResult::Error;
  }

  SettingsValues settings = LoadSettingsFromUserDir(user_dir);
  if (options.initial_eight_controller_mode.has_value())
    settings.eight_controller_mode = *options.initial_eight_controller_mode;
  party::Seats party_seats;
  int selected_seat = 0;
  if (settings.eight_controller_mode)
    AutoAssignPartySeats(party_seats, all_pads);
  ControlBindings controls = LoadControlsFromUserDir(user_dir);
  const ControlBindings controls_loaded = controls;
  ControlsUi controls_ui;
  controls_ui.view = options.controls_view == "gamepad" ? 1 : 0;
  if (options.demo_capture_row >= 0 && options.demo_capture_row < kPadActionCount)
    StartCapture(controls_ui, options.demo_capture_row, std::clamp(options.demo_capture_slot, 0, 1));
  NetplayUi net_ui;
  std::snprintf(net_ui.nickname, sizeof(net_ui.nickname), "%s", settings.netplay_nickname.c_str());
  std::snprintf(net_ui.port, sizeof(net_ui.port), "%d", settings.netplay_port);
  if (settings.netplay_address != "127.0.0.1")  // the default isn't a real host: show the hint
    std::snprintf(net_ui.address, sizeof(net_ui.address), "%s", settings.netplay_address.c_str());
  net_ui.local_addrs = LocalAddresses();
  net_ui.has_tailscale = std::any_of(net_ui.local_addrs.begin(), net_ui.local_addrs.end(),
                                     [](const LocalAddress &a) { return a.kind == AddressKind::Tailscale; });
  net_ui.demo_copied = options.demo_copied;
  char rand_seed_buf[16] = {};
  std::snprintf(rand_seed_buf, sizeof(rand_seed_buf), "%u",
                settings.randomizer_seed == 0 ? 1u : settings.randomizer_seed);
  int nav_cooldown = 0;  // frames the gamepad stays out of the window's navigation after a capture
  Tab current_tab = Tab::Display;
  SettingsResult result = SettingsResult::Quit;
  bool running = true;
  bool request_play = false;
  int request_net = 0;  // 1 = Host, 2 = Join
  int pending_net_compile = 0;  // 1 = Host, 2 = Join waiting for "Compile now" confirmation
  bool net_compile_confirmed = false;
  bool request_compile_info = options.demo_info_open;
  bool request_mp_compile_modal = options.demo_multiplayer_modal;
  bool request_quit_modal = false;
  std::string save_error;

  // Query pack status asynchronously so the settings window never waits for MP7RecompPrepare.
  PackStatus pack_status;
  std::mutex pack_status_mutex;
  std::atomic<bool> pack_status_ready{false};
  std::thread pack_status_thread;
  if (options.demo_pack_status.has_value()) {
    pack_status = *options.demo_pack_status;
  } else if (!options.prepare_exe.empty() && !options.data_dir.empty()) {
    const std::filesystem::path prep = options.prepare_exe;
    const std::filesystem::path data = options.data_dir;
    const int jobs = options.max_pack_jobs;
    pack_status_thread = std::thread([prep, data, jobs, &pack_status, &pack_status_mutex,
                                      &pack_status_ready] {
      const PackStatus queried = QueryPackStatus(prep, data, jobs);
      {
        std::lock_guard lock(pack_status_mutex);
        pack_status = queried;
      }
      pack_status_ready.store(true, std::memory_order_release);
    });
  }
  PackStatus current_pack_status = pack_status;

  const bool auto_shots = !options.screenshot_dir.empty();
  const std::optional<Tab> single_shot_tab =
      options.only_tab.empty() ? std::nullopt : ParseTabName(options.only_tab);
  int auto_tab_index = single_shot_tab.has_value() ? static_cast<int>(*single_shot_tab) : 0;
  int auto_warmup_frames = 0;

  while (running) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      if (controls_ui.capture.active) {
        // Capturing a binding: the next key or gamepad input is the answer, not navigation.
        CaptureState &cap = controls_ui.capture;
        const PadAction action = static_cast<PadAction>(cap.action);
        bool consumed = true;
        bool finished = false;
        switch (event.type) {
          case SDL_EVENT_KEY_DOWN: {
            if (event.key.repeat)
              break;
            const int code = static_cast<int>(event.key.scancode);
            if (code == SDL_SCANCODE_ESCAPE) {
              finished = true;
            } else if (code == SDL_SCANCODE_DELETE || code == SDL_SCANCODE_BACKSPACE) {
              if (cap.gamepad)
                AssignGamepad(controls, action, cap.slot, GamepadInput{});
              else
                AssignKey(controls, action, cap.slot, 0);
              finished = true;
            } else if (!cap.gamepad && !IsReservedKey(code)) {
              AssignKey(controls, action, cap.slot, code);
              finished = true;
            }
            break;
          }
          case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            if (cap.gamepad) {
              AssignGamepad(controls, action, cap.slot,
                            GamepadInput{GamepadInput::Kind::Button, static_cast<int>(event.gbutton.button), 1});
              finished = true;
            }
            break;
          case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            if (cap.gamepad && std::abs(static_cast<int>(event.gaxis.value)) > 20000) {
              const int axis = static_cast<int>(event.gaxis.axis);
              const bool trigger = axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
              if (!trigger || event.gaxis.value > 0) {
                AssignGamepad(controls, action, cap.slot,
                              GamepadInput{GamepadInput::Kind::Axis, axis, event.gaxis.value < 0 ? -1 : 1});
                finished = true;
              }
            }
            break;
          case SDL_EVENT_GAMEPAD_BUTTON_UP:
          case SDL_EVENT_TEXT_INPUT:
          case SDL_EVENT_TEXT_EDITING:
            break;
          default:
            consumed = false;  // mouse, window, key-up (ImGui must see them go up) and the rest
            break;
        }
        if (finished) {
          cap.active = false;
          nav_cooldown = 8;
        }
        if (consumed)
          continue;
      }
      if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
          event.key.key == SDLK_V && (event.key.mod & SDL_KMOD_CTRL) &&
          current_tab == Tab::Multiplayer && net_ui.host_addr_active) {
        if (char *clip = SDL_GetClipboardText()) {
          int fallback_port = settings.netplay_port;
          ParsePortText(net_ui.port, &fallback_port);
          if (const auto extracted = ExtractInviteAddress(clip, net_ui.has_tailscale, fallback_port)) {
            std::snprintf(net_ui.address, sizeof(net_ui.address), "%s", extracted->c_str());
            // Clear the active input so ImGui reloads net_ui.address instead of keeping its stale TextA.
            ImGui::ClearActiveID();
            SDL_free(clip);
            continue;
          }
          SDL_free(clip);
        }
      }
      ImGui_ImplSDL3_ProcessEvent(&event);
      switch (event.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
          result = SettingsResult::Quit;
          running = false;
          break;
        case SDL_EVENT_GAMEPAD_ADDED: {
          const bool already_open = std::any_of(all_pads.begin(), all_pads.end(), [&](const auto &entry) {
            return entry.first == event.gdevice.which;
          });
          if (!already_open) {
            if (SDL_Gamepad *pad = SDL_OpenGamepad(event.gdevice.which))
              all_pads.emplace_back(event.gdevice.which, pad);
          }
          break;
        }
        case SDL_EVENT_GAMEPAD_REMOVED:
          party_seats.Remove(event.gdevice.which);
          all_pads.erase(std::remove_if(all_pads.begin(), all_pads.end(),
                                        [&](const auto &entry) {
                                          if (entry.first != event.gdevice.which)
                                            return false;
                                          SDL_CloseGamepad(entry.second);
                                          return true;
                                        }),
                         all_pads.end());
          break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
          if (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH &&
              current_tab == Tab::Multiplayer && settings.eight_controller_mode &&
              !io.WantTextInput &&
              !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
            party_seats.Assign(selected_seat, event.gbutton.which);
            const int next_empty = party_seats.FirstEmpty();
            if (next_empty >= 0)
              selected_seat = next_empty;
          } else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_START && !io.WantTextInput) {
            request_play = true;
          } else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST) {
            if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
              request_quit_modal = true;
          }
          break;
        case SDL_EVENT_KEY_DOWN:
          if (!event.key.repeat) {
            if ((event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) &&
                !g_enter_local && !io.WantTextInput &&
                !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
              request_play = true;
            } else if (event.key.key == SDLK_ESCAPE && !io.WantTextInput &&
                       !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
              request_quit_modal = true;
            }
          }
          break;
        default:
          break;
      }
    }

    if (pack_status_ready.exchange(false, std::memory_order_acq_rel)) {
      std::lock_guard lock(pack_status_mutex);
      current_pack_status = pack_status;
    }

    if (auto_shots)
      current_tab = static_cast<Tab>(auto_tab_index);

    // Capture bookkeeping: a gamepad capture times out, leaving the tab ends it, and the
    // gamepad stays out of the window's navigation while capturing and until the captured
    // button is released (else the press that set a binding would also press a widget).
    if (controls_ui.capture.active &&
        (current_tab != Tab::Controls ||
         (controls_ui.capture.gamepad && !auto_shots && SDL_GetTicks() - controls_ui.capture.started_ms > 10000)))
      controls_ui.capture.active = false;
    if (controls_ui.capture.active) {
      nav_cooldown = 8;
    } else if (nav_cooldown > 0) {
      bool held = false;
      for (const auto &[id, pad] : all_pads) {
        (void)id;
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && !held; ++b)
          held = SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(b));
        held = held || SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8000 ||
               SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8000;
      }
      nav_cooldown = held ? 8 : nav_cooldown - 1;
    }
    if (nav_cooldown > 0)
      io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
    else
      io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    g_enter_local = false;

    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    const ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    constexpr ImGuiWindowFlags kRootFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::Begin("##settings_root", nullptr, kRootFlags);

    const float s = display_scale;
    const float footer_h = 68.0f * s;
    const float sidebar_w = 212.0f * s;
    const float body_h = std::max(120.0f * s, vp->Size.y - footer_h);

    // ------------------------------------------------------------------
    // Left sidebar
    // ------------------------------------------------------------------
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kColBgSidebar);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * s, 24.0f * s));
    ImGui::BeginChild("##sidebar", ImVec2(sidebar_w, body_h),
                      ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
                      ImGuiWindowFlags_NoScrollbar);
    {
      ImDrawList *dl = ImGui::GetWindowDrawList();
      const ImVec2 win_pos = ImGui::GetWindowPos();
      const ImVec2 top = ImGui::GetCursorScreenPos();

      // Right vertical divider separating sidebar from main content.
      dl->AddLine(ImVec2(win_pos.x + sidebar_w - 1.0f, win_pos.y),
                  ImVec2(win_pos.x + sidebar_w - 1.0f, win_pos.y + body_h),
                  ImGui::ColorConvertFloat4ToU32(kColDivider), 1.0f);

      float brand_h;
      if (logo) {
        const ImVec2 p0(std::floor(win_pos.x + (sidebar_w - logo->w) * 0.5f), std::floor(win_pos.y + 16.0f * s));
        dl->AddImage(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(logo)), p0,
                     ImVec2(p0.x + logo->w, p0.y + logo->h));
        brand_h = p0.y + logo->h - top.y - 8.0f * s;
      } else {
        const float brand_size = fonts.brand->LegacySize;
        dl->AddText(fonts.brand, brand_size, top,
                    ImGui::ColorConvertFloat4ToU32(kColText), "MARIO PARTY 7");
        const float rec_size = fonts.small_reg->LegacySize;
        DrawTrackedText(dl, fonts.small_reg, rec_size,
                        ImVec2(top.x, top.y + brand_size + 3.0f * s),
                        ImGui::ColorConvertFloat4ToU32(kColTextMuted), "RECOMPILED", 1.8f * s);
        brand_h = brand_size + rec_size;
      }

      ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + brand_h + 22.0f * s));
      DrawHorizontalDivider(sidebar_w - 36.0f * s, ImGui::ColorConvertFloat4ToU32(kColDivider));
      float nav_y = top.y + brand_h + 40.0f * s;

      for (int t = 0; t < kTabCount; ++t) {
        const Tab tab = static_cast<Tab>(t);
        const bool selected = (current_tab == tab);
        const float nav_w = sidebar_w - 36.0f * s;
        const float nav_h = 36.0f * s;
        const ImVec2 np0(top.x, nav_y);
        const ImVec2 np1(np0.x + nav_w, np0.y + nav_h);
        ImGui::SetCursorScreenPos(np0);

        ImGui::PushID(t);
        if (NavButton("##nav_item", ImVec2(nav_w, nav_h)))
          current_tab = tab;
        const bool hovered = ImGui::IsItemHovered();
        const bool focused = ImGui::IsItemFocused();
        ImGui::PopID();

        const float nav_rounding = nav_h * 0.5f;
        if (selected) {
          dl->AddRectFilled(np0, np1,
                            ImGui::ColorConvertFloat4ToU32(hovered ? kColAccentHover : kColAccent),
                            nav_rounding);
        } else if (hovered) {
          dl->AddRectFilled(np0, np1, IM_COL32(255, 255, 255, 14), nav_rounding);
        }
        if (focused && ImGui::GetIO().NavVisible)
          DrawFocusRing(dl, np0, np1, nav_rounding, s);

        ImFont *nfont = selected ? fonts.semibold : fonts.regular;
        const float nsize = ImGui::GetFontSize();
        const ImVec2 tsz = CalcTextSize(nfont, nsize, TabName(tab));
        const ImVec4 tcol = selected ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                     : (hovered ? kColText : kColTextMuted);
        dl->AddText(nfont, nsize,
                    ImVec2(np0.x + 16.0f * s, np0.y + (nav_h - tsz.y) * 0.5f - 0.5f * s),
                    ImGui::ColorConvertFloat4ToU32(tcol), TabName(tab));

        nav_y += nav_h + 6.0f * s;
      }

      if (!options.version.empty()) {
        const float bottom_y = body_h - 36.0f * s;
        if (ImGui::GetCursorPosY() < bottom_y)
          ImGui::SetCursorPosY(bottom_y);
        const std::string ver_label = "Version " + options.version;
        dl->AddText(fonts.small_reg, fonts.small_reg->LegacySize,
                    ImGui::GetCursorScreenPos(),
                    ImGui::ColorConvertFloat4ToU32(kColTextDim), ver_label.c_str());
        ImGui::Dummy(ImVec2(0.0f, fonts.small_reg->LegacySize));
      }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // ------------------------------------------------------------------
    // Main content area
    // ------------------------------------------------------------------
    const float content_pad_x = 34.0f * s;
    const float content_pad_y = 18.0f * s;
    const float row_pad_y = 12.0f * s;

    ImGui::SameLine(0.0f, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kColBgMain);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(content_pad_x, content_pad_y));
    ImGui::BeginChild("##content", ImVec2(0.0f, body_h),
                      ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened);
    {
      if (current_tab == Tab::Display) {
        DrawSectionHeader("Display", TabEyebrow(Tab::Display),
                          "Graphics backend, resolution, windowing, and frame pacing.",
                          fonts, s);
        if (DrawCompileModeRow(settings.compile_mode, current_pack_status, fonts, s, row_pad_y, true))
          request_compile_info = true;
        if (options.show_language)
          DrawChoiceRow("Language",
                        "The European game's language without a save. After that, change it under LANGUAGE on the title screen.",
                        "language", kLanguageChoices, settings.language, fonts, s, row_pad_y, true);
#if defined(_WIN32)  // elsewhere there is only one: Vulkan on Linux, Metal on macOS
        DrawChoiceRow("Graphics Backend",
                      "Vulkan is the default; try Direct3D 12 or Direct3D 11 if you see problems.",
                      "backend", kBackendChoices, settings.backend, fonts, s, row_pad_y, true);
#endif
        DrawChoiceRow("Internal Resolution",
                      "Internal GameCube EFB rendering scale, independent of window size.",
                      "resolution", kResolutionChoices, settings.resolution, fonts, s, row_pad_y, true);
        DrawBoolChoiceRow("Display Mode",
                          "Start in fullscreen or a resizable window. Press F11 in-game to toggle.",
                          "fullscreen", kDisplayModeChoices, settings.fullscreen, fonts, s, row_pad_y, true);
        DrawChoiceRow("Aspect Ratio",
                      "16:9 Widescreen patches the game to show more of the scene. Netplay always uses 4:3.",
                      "aspect", kAspectChoices, settings.aspect_ratio, fonts, s, row_pad_y, true);
        DrawBoolChoiceRow("VSync",
                          "Off gives lowest input lag and works with VRR (FreeSync / G-Sync).",
                          "vsync", kVsyncChoices, settings.vsync, fonts, s, row_pad_y, true);
        {
          std::string cap_str = settings.frame_rate_cap == 30 ? "30" : "60";
          DrawChoiceRow("Frame Rate Cap",
                        options.show_language
                            ? "The European game's full speed is 50 FPS. 30 FPS shows half of them, for less GPU load."
                            : "60 FPS is native speed. 30 FPS lowers GPU load and power use.",
                        "frame_cap", kFrameCapChoices, cap_str, fonts, s, row_pad_y, true);
          settings.frame_rate_cap = (cap_str == "30") ? 30 : 60;
        }
        DrawToggleRow("Show FPS in Window Title",
                      "Displayed in the title bar when windowed.",
                      "show_fps", settings.show_fps_in_title, fonts, s, row_pad_y, false);
        ImGui::Dummy(ImVec2(0.0f, 28.0f * s));  // room for the group title on the box's top edge
        DrawPresetsBar(settings, fonts, s);
        ImGui::Dummy(ImVec2(0.0f, 10.0f * s));
      } else if (current_tab == Tab::Quality) {
        DrawSectionHeader("Quality", TabEyebrow(Tab::Quality),
                          "Image sharpening, anti-aliasing, and shader compilation.",
                          fonts, s);
        DrawChoiceRow("Anti-Aliasing",
                      "Smooths jagged edges. MSAA is cheaper; SSAA also smooths textures at higher GPU cost.",
                      "aa", kAaChoices, settings.antialiasing, fonts, s, row_pad_y, true);
        DrawChoiceRow("Anisotropic Filtering",
                      "Keeps floor and board textures sharp at steep angles. Very cheap on modern GPUs.",
                      "af", kAfChoices, settings.anisotropic_filtering, fonts, s, row_pad_y, true);
        DrawChoiceRow("Output Scaling Filter",
                      "Sharp Bilinear suits 1x/2x resolution; Area Sampling is best when supersampling.",
                      "scaling", kScalingChoices, settings.scaling_filter, fonts, s, row_pad_y, true);
        DrawChoiceRow("Shader Compilation",
                      "Hybrid UberShaders avoids pop-in on desktop; Async Skip reduces stutter on iGPUs.",
                      "shader", kShaderChoices, settings.shader_mode, fonts, s, row_pad_y, false);
        ImGui::Dummy(ImVec2(0.0f, 10.0f * s));
      } else if (current_tab == Tab::Audio) {
        DrawSectionHeader("Audio", TabEyebrow(Tab::Audio),
                          "Audio output, master volume, and GameCube Microphone (Slot B).",
                          fonts, s);
        DrawVolumeRow("Master Volume",
                      "Overall game audio level (0 to 100%). Command-line --volume overrides this.",
                      "audio_volume", settings.audio_volume, fonts, s, row_pad_y, true);
        DrawBoolChoiceRow("Audio Output",
                          "Enable or mute game audio output. Command-line --mute overrides this.",
                          "audio_mute", kAudioOutputChoices, settings.audio_mute, fonts, s, row_pad_y, true);
        DrawBoolChoiceRow("GameCube Microphone (Slot B)",
                          "Uses your default mic via Cubeb. Hold Back/Select, L1 (gamepad), or M (keyboard) to talk.",
                          "audio_mic", kMicChoices, settings.audio_microphone, fonts, s, row_pad_y, false);
        ImGui::Dummy(ImVec2(0.0f, 10.0f * s));
      } else if (current_tab == Tab::Controls) {
        DrawControlsTab(controls, controls_ui, all_pads, fonts, s);
      } else if (current_tab == Tab::Multiplayer) {
        const int net = DrawMultiplayerTab(settings, net_ui, party_seats, selected_seat,
                                           all_pads, options.version, fonts, s, row_pad_y);
        if (net != 0)
          request_net = net;
      } else if (current_tab == Tab::Randomizer) {
        DrawSectionHeader(
            "Randomizer (WIP)", TabEyebrow(Tab::Randomizer),
            "Experimental runtime randomizer (work in progress). Game files are never modified; achievements are marked Casual while enabled.",
            fonts, s);
        DrawToggleRow("Enable Randomizer (WIP)",
                      "Applies deterministic randomization in memory using the seed below.",
                      "randomizer_enabled", settings.randomizer_enabled, fonts, s, row_pad_y,
                      settings.randomizer_enabled);
        if (settings.randomizer_enabled) {
          // Seed input + New Seed button row
          {
            const float avail_w = ImGui::GetContentRegionAvail().x;
            const ImVec2 row_pos = ImGui::GetCursorScreenPos();
            const float btn_w = 112.0f * s;
            const float btn_h = 32.0f * s;
            const float field_w = 148.0f * s;
            const float gap = 10.0f * s;
            const float right_w = field_w + gap + btn_w;
            const float left_max_w = std::max(140.0f * s, avail_w - right_w - 28.0f * s);
            const char *label = "Seed";
            const char *help = "Same seed gives identical shuffles across Windows, Linux, and macOS (required to match in netplay).";
            ImDrawList *dl = ImGui::GetWindowDrawList();
            const float title_sz = ImGui::GetFontSize();
            const float help_sz = ImGui::GetFontSize() * 0.88f;
            const ImVec2 help_rect = fonts.regular->CalcTextSizeA(help_sz, left_max_w, left_max_w, help);
            const float text_gap = 4.0f * s;
            const float text_block_h = title_sz + text_gap + help_rect.y;
            const float row_h = std::max(text_block_h, btn_h) + row_pad_y * 2.0f;
            const float text_top = row_pos.y + (row_h - text_block_h) * 0.5f;
            dl->AddText(fonts.semibold, title_sz, ImVec2(row_pos.x, text_top),
                        ImGui::ColorConvertFloat4ToU32(kColText), label);
            dl->AddText(fonts.regular, help_sz, ImVec2(row_pos.x, text_top + title_sz + text_gap),
                        ImGui::ColorConvertFloat4ToU32(kColTextMuted), help, nullptr, left_max_w);

            const float ctrl_y = row_pos.y + (row_h - btn_h) * 0.5f;
            ImGui::SetCursorScreenPos(ImVec2(row_pos.x + avail_w - right_w, ctrl_y));
            DrawPillInput("##randomizer_seed", rand_seed_buf, sizeof(rand_seed_buf), field_w, "12345",
                          ImGuiInputTextFlags_CharsDecimal, s);
            ImGui::SetCursorScreenPos(ImVec2(row_pos.x + avail_w - btn_w, ctrl_y));
            if (DrawPillButton("New Seed", ImVec2(btn_w, btn_h), false, fonts, s)) {
              std::random_device rd;
              const std::uint32_t fresh = 100000u + (rd() % 900000u);
              settings.randomizer_seed = fresh;
              std::snprintf(rand_seed_buf, sizeof(rand_seed_buf), "%u", fresh);
            }
            ImGui::SetCursorScreenPos(ImVec2(row_pos.x, row_pos.y + row_h));
            DrawHorizontalDivider(avail_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
          }
          DrawToggleRow("Shuffle Minigames",
                        "Shuffles minigames within each category so teams and previews stay intact.",
                        "randomizer_shuffle_minigames", settings.randomizer_shuffle_minigames,
                        fonts, s, row_pad_y, true);
          DrawToggleRow("Shuffle Board Spaces",
                        "Shuffles Blue, Red, Duel, DK, and Bowser spaces while keeping Start, Star, Shop, and ? spaces safe.",
                        "randomizer_shuffle_board_spaces", settings.randomizer_shuffle_board_spaces,
                        fonts, s, row_pad_y, true);
          DrawToggleRow("Randomize Orb Prices",
                        "Randomizes Orb Shop prices between 5 and 30 coins.",
                        "randomizer_randomize_orb_prices", settings.randomizer_randomize_orb_prices,
                        fonts, s, row_pad_y, true);
          DrawToggleRow("Random Starting Coins",
                        "Gives each player a random starting coin total (5-50) when a board begins.",
                        "randomizer_randomize_starting_coins", settings.randomizer_randomize_starting_coins,
                        fonts, s, row_pad_y, false);
        }
        ImGui::Dummy(ImVec2(0.0f, 10.0f * s));
      }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // ------------------------------------------------------------------
    // Footer bar (no "Show this screen at startup" checkbox)
    // ------------------------------------------------------------------
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kColBgSidebar);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * s, 0.0f));
    ImGui::BeginChild("##footer", ImVec2(0.0f, footer_h),
                      ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
                      ImGuiWindowFlags_NoScrollbar);
    {
      ImDrawList *dl = ImGui::GetWindowDrawList();
      const ImVec2 fp = ImGui::GetWindowPos();
      dl->AddLine(fp, ImVec2(fp.x + vp->Size.x, fp.y),
                  ImGui::ColorConvertFloat4ToU32(kColDivider), 1.0f);

      const char *hint = !save_error.empty()
          ? save_error.c_str()
          : controls_ui.capture.active
              ? (controls_ui.capture.gamepad
                     ? "Press a gamepad button, or move a stick or trigger  \u2022  Delete: clear  \u2022  Esc: cancel"
                     : "Press a key  \u2022  Delete or Backspace: clear  \u2022  Esc: cancel")
              : "Arrows/D-Pad: Navigate  \u2022  Enter/A: Select  \u2022  Start: Play  \u2022  Esc/B: Quit";
      const ImVec4 hint_col = save_error.empty() ? kColTextDim : kColError;
      const float h_size = fonts.small_reg->LegacySize;
      const ImVec2 h_sz = CalcTextSize(fonts.small_reg, h_size, hint);
      dl->AddText(fonts.small_reg, h_size,
                  ImVec2(fp.x + 22.0f * s, fp.y + (footer_h - h_sz.y) * 0.5f),
                  ImGui::ColorConvertFloat4ToU32(hint_col), hint);

      const float btn_h = 36.0f * s;
      const float restore_w = 138.0f * s;
      const float quit_w = 80.0f * s;
      const float play_w = 104.0f * s;
      const float gap = 10.0f * s;
      const float right_total = restore_w + quit_w + play_w + gap * 2.0f;
      const float right_x = std::max(fp.x + vp->Size.x - right_total - 24.0f * s,
                                     fp.x + 22.0f * s + h_sz.x + 24.0f * s);
      const float btn_y = fp.y + (footer_h - btn_h) * 0.5f;

      ImGui::SetCursorScreenPos(ImVec2(right_x, btn_y));
      if (DrawPillButton("Restore defaults", ImVec2(restore_w, btn_h), false, fonts, s)) {
        const SettingsValues keep = settings;
        settings = DefaultSettingsValues();
        // The netplay choices (nickname, port, address, buffer) aren't display settings.
        settings.netplay_nickname = keep.netplay_nickname;
        settings.netplay_address = keep.netplay_address;
        settings.netplay_port = keep.netplay_port;
        settings.netplay_buffer = keep.netplay_buffer;
        std::snprintf(rand_seed_buf, sizeof(rand_seed_buf), "%u", settings.randomizer_seed);
        save_error.clear();
      }
      ImGui::SetCursorScreenPos(ImVec2(right_x + restore_w + gap, btn_y));
      if (DrawPillButton("Quit", ImVec2(quit_w, btn_h), false, fonts, s)) {
        result = SettingsResult::Quit;
        running = false;
      }
      ImGui::SetCursorScreenPos(ImVec2(right_x + restore_w + quit_w + gap * 2.0f, btn_y));
      if (DrawPillButton("Play", ImVec2(play_w, btn_h), true, fonts, s))
        request_play = true;
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // Game Compilation (i) info modal
    if (request_compile_info) {
      ImGui::OpenPopup("Game Compilation##info_modal");
      request_compile_info = false;
    }
    const float info_modal_w = std::min(560.0f * s, vp->Size.x - 48.0f * s);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(info_modal_w, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * s, 20.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kColBgPopup);
    ImGui::PushStyleColor(ImGuiCol_Border, kColBorder);
    if (ImGui::BeginPopupModal("Game Compilation##info_modal", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
      if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))
        ImGui::CloseCurrentPopup();
      const float wrap_w = info_modal_w - 48.0f * s;
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap_w);

      std::string play_desc = "Start now. The rest compiles in the background while you play";
      if (current_pack_status.valid) {
        play_desc += " (" +
                     (current_pack_status.eta_background >= 0
                          ? FormatApproxTime(current_pack_status.eta_background)
                          : std::string("time not measured yet")) +
                     ")";
      }
      play_desc += ". If you reach a minigame that isn't ready, the game waits for it";
      if (current_pack_status.valid) {
        if (current_pack_status.eta_median_minigame >= 0)
          play_desc += ", " + FormatApproxTime(current_pack_status.eta_median_minigame) + " on this PC.";
        else
          play_desc += " (time not measured yet).";
      } else {
        play_desc += ".";
      }

      std::string first_desc = "The game starts when everything is ready";
      if (current_pack_status.valid) {
        if (current_pack_status.eta_full >= 0)
          first_desc += ", " + FormatApproxTime(current_pack_status.eta_full) + " on this PC.";
        else
          first_desc += " (time not measured yet).";
      } else {
        first_desc += ".";
      }
      first_desc += " No waiting in the game afterwards.";

      ImGui::PushFont(fonts.semibold);
      ImGui::TextUnformatted("Play while compiling");
      ImGui::PopFont();
      ImGui::PushStyleColor(ImGuiCol_Text, kColTextMuted);
      ImGui::TextWrapped("%s", play_desc.c_str());
      ImGui::PopStyleColor();

      ImGui::Dummy(ImVec2(0.0f, 10.0f * s));
      ImGui::PushFont(fonts.semibold);
      ImGui::TextUnformatted("Compile everything first");
      ImGui::PopFont();
      ImGui::PushStyleColor(ImGuiCol_Text, kColTextMuted);
      ImGui::TextWrapped("%s", first_desc.c_str());
      ImGui::PopStyleColor();

      ImGui::Dummy(ImVec2(0.0f, 12.0f * s));
      DrawHorizontalDivider(wrap_w, ImGui::ColorConvertFloat4ToU32(kColDivider));
      ImGui::Dummy(ImVec2(0.0f, 10.0f * s));
      ImGui::PushStyleColor(ImGuiCol_Text, kColTextMuted);
      ImGui::TextWrapped(
          "This happens only once, and again after some updates. Closing the game keeps finished "
          "parts. Online multiplayer needs everything compiled first.");
      ImGui::PopStyleColor();

      ImGui::PopTextWrapPos();
      ImGui::Dummy(ImVec2(0.0f, 16.0f * s));
      if (DrawPillButton("Close", ImVec2(104.0f * s, 34.0f * s), true, fonts, s))
        ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    // Multiplayer compile-first modal (Host / Join while packs are missing)
    if (request_mp_compile_modal) {
      ImGui::OpenPopup("Compile Before Multiplayer##mp_compile_modal");
      request_mp_compile_modal = false;
    }
    const float mp_modal_w = std::min(500.0f * s, vp->Size.x - 48.0f * s);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(mp_modal_w, 0.0f), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * s, 20.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kColBgPopup);
    ImGui::PushStyleColor(ImGuiCol_Border, kColBorder);
    if (ImGui::BeginPopupModal("Compile Before Multiplayer##mp_compile_modal", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
      if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) {
        pending_net_compile = 0;
        ImGui::CloseCurrentPopup();
      }
      const float wrap_w = mp_modal_w - 48.0f * s;
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap_w);
      ImGui::TextWrapped(
          "Online multiplayer needs everything compiled first so all PCs keep the same pace.");
      if (current_pack_status.HasMissing()) {
        ImGui::Dummy(ImVec2(0.0f, 8.0f * s));
        std::string progress_line = std::to_string(current_pack_status.ready) + " of " +
                                    std::to_string(current_pack_status.total) + " parts ready";
        if (current_pack_status.eta_full >= 0)
          progress_line += ", " + FormatApproxTime(current_pack_status.eta_full) + " left on this PC.";
        else
          progress_line += ".";
        ImGui::PushStyleColor(ImGuiCol_Text, kColTextMuted);
        ImGui::TextWrapped("%s", progress_line.c_str());
        ImGui::PopStyleColor();
      }
      ImGui::PopTextWrapPos();
      ImGui::Dummy(ImVec2(0.0f, 16.0f * s));
      if (DrawPillButton("Cancel", ImVec2(104.0f * s, 34.0f * s), false, fonts, s)) {
        pending_net_compile = 0;
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine(0.0f, 10.0f * s);
      if (DrawPillButton("Compile now", ImVec2(132.0f * s, 34.0f * s), true, fonts, s)) {
        request_net = pending_net_compile != 0 ? pending_net_compile : 1;
        pending_net_compile = 0;
        net_compile_confirmed = true;
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    // Quit confirmation modal (from Esc / Gamepad B)
    if (request_quit_modal) {
      ImGui::OpenPopup("Quit Mario Party 7?");
      request_quit_modal = false;
    }
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * s, 20.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12.0f * s);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kColBgPopup);
    ImGui::PushStyleColor(ImGuiCol_Border, kColBorder);
    if (ImGui::BeginPopupModal("Quit Mario Party 7?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
      ImGui::TextUnformatted("Exit without launching Mario Party 7?");
      ImGui::Dummy(ImVec2(0.0f, 14.0f * s));
      if (DrawPillButton("Cancel", ImVec2(104.0f * s, 34.0f * s), false, fonts, s))
        ImGui::CloseCurrentPopup();
      ImGui::SameLine(0.0f, 10.0f * s);
      if (DrawPillButton("Quit", ImVec2(104.0f * s, 34.0f * s), true, fonts, s)) {
        result = SettingsResult::Quit;
        running = false;
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    ImGui::End();
    if (request_play || request_net != 0) {
      const int net = request_net;
      request_play = false;
      request_net = 0;
      bool ok = true;
      save_error.clear();

      // The Multiplayer tab's fields go into the settings: what is valid always, and for
      // Host / Join everything the session needs must be.
      int port = settings.netplay_port;
      const bool port_ok = ParsePortText(net_ui.port, &port);
      std::string nick = net_ui.nickname;
      {
        std::size_t start = 0;
        while (start < nick.size() && std::isspace(static_cast<unsigned char>(nick[start])))
          ++start;
        std::size_t end = nick.size();
        while (end > start && std::isspace(static_cast<unsigned char>(nick[end - 1])))
          --end;
        nick = nick.substr(start, end - start);
      }
      const bool nick_ok = IsValidNetplayNickname(nick);
      std::string host_address;
      int host_port = 0;
      const bool addr_ok = ParseHostAddress(net_ui.address, &host_address, &host_port);
      if (nick_ok)
        settings.netplay_nickname = nick;
      if (port_ok)
        settings.netplay_port = port;
      {
        std::string seed_text = rand_seed_buf;
        try {
          std::size_t pos = 0;
          const unsigned long long parsed = std::stoull(seed_text, &pos);
          if (pos == seed_text.size() && parsed <= 0xFFFFFFFFull)
            settings.randomizer_seed = parsed == 0 ? 1u : static_cast<std::uint32_t>(parsed);
        } catch (...) {
        }
      }
      if (net == 2 && addr_ok) {
        settings.netplay_address = host_address;
        if (host_port > 0)
          settings.netplay_port = host_port;
      } else if (net == 0 && addr_ok && net_ui.address[0]) {
        settings.netplay_address = host_address;
      }
      if (net != 0) {
        if (!nick_ok) {
          save_error = "Enter a nickname of 1 to 30 characters on the Multiplayer tab.";
          ok = false;
        } else if (!port_ok) {
          save_error = "The port must be a number from 1 to 65535.";
          ok = false;
        } else if (net == 2 && !addr_ok) {
          save_error = "Enter the host's IP address, for example 192.168.1.20 or 192.168.1.20:2626.";
          ok = false;
        }
        if (!ok)
          current_tab = Tab::Multiplayer;
      }
      if (ok && net != 0 && current_pack_status.HasMissing() && !net_compile_confirmed) {
        pending_net_compile = net;
        request_mp_compile_modal = true;
        ok = false;
      }
      if (ok) {
        net_compile_confirmed = false;
        std::string err;
        if (!SaveSettingsToUserDir(user_dir, settings, &err)) {
          save_error = "Could not save config.ini: " + err;
        } else if (controls != controls_loaded && !SaveControlsToUserDir(user_dir, controls, &err)) {
          save_error = "Could not save the controls to config.ini: " + err;
        } else {
          result = net == 1 ? SettingsResult::Host : net == 2 ? SettingsResult::Join : SettingsResult::Play;
          if (options.out_party_seats)
            *options.out_party_seats = party_seats;
          running = false;
        }
      }
    }

    ImGui::Render();
    SDL_SetRenderDrawColor(renderer, 18, 19, 22, 255);
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);

    if (auto_shots && running) {
      if (++auto_warmup_frames >= 2) {
        const std::filesystem::path shot_path =
            options.screenshot_dir / ((single_shot_tab.has_value() && !options.shot_name.empty())
                                          ? options.shot_name
                                          : std::string(TabScreenshotName(static_cast<Tab>(auto_tab_index))));
        SaveRendererScreenshot(renderer, shot_path);
        auto_warmup_frames = 0;
        if (single_shot_tab.has_value()) {
          request_play = true;
        } else {
          ++auto_tab_index;
          if (auto_tab_index >= kTabCount)
            request_play = true;
        }
      }
    }

    SDL_RenderPresent(renderer);
  }

  if (pack_status_thread.joinable())
    pack_status_thread.join();

  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();

  const bool keep_gamepad_ids =
      options.out_party_seats != nullptr &&
      settings.eight_controller_mode &&
      (result == SettingsResult::Play || result == SettingsResult::Host ||
       result == SettingsResult::Join);

  if (logo)
    SDL_DestroyTexture(logo);
  for (auto &[id, pad] : all_pads)
    SDL_CloseGamepad(pad);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_QuitSubSystem(keep_gamepad_ids ? SDL_INIT_VIDEO : (SDL_INIT_VIDEO | SDL_INIT_GAMEPAD));

  return result;
}

}  // namespace gp7
