#include "settings_ui.hpp"

#include "settings_config.hpp"

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace gp7 {
namespace {

struct ChoiceItem {
  const char *value;
  const char *label;
};

constexpr ChoiceItem kBackendChoices[] = {
    {"Vulkan", "Vulkan"},
    {"D3D12", "Direct3D 12"},
    {"D3D", "Direct3D 11"},
};

constexpr ChoiceItem kResolutionChoices[] = {
    {"640x528", "1x Native (640x528)"},
    {"1280x720", "2x (1280x720)"},
    {"1920x1080", "3x (1920x1080)"},
    {"2560x1440", "4x (2560x1440)"},
    {"3840x2160", "6x (3840x2160)"},
    {"5120x2880", "8x (5120x2880)"},
    {"auto", "Auto (Match Window Size)"},
};

constexpr ChoiceItem kAspectChoices[] = {
    {"auto", "Original 4:3"},
    {"16:9", "16:9 Widescreen (Experimental)"},
    {"stretch", "Stretch to Window"},
};

constexpr ChoiceItem kVsyncChoices[] = {
    {"false", "Off (Recommended for VRR / FreeSync / G-Sync)"},
    {"true", "On (Fixed 60 Hz Monitors)"},
};

constexpr ChoiceItem kFrameCapChoices[] = {
    {"60", "60 FPS (Native)"},
    {"30", "30 FPS (Low-End / Power Saving)"},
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
    {"hybrid", "Hybrid UberShaders (Desktop Default)"},
    {"async_skip", "Async Skip Drawing (Fastest on Handhelds / iGPUs)"},
};

constexpr ChoiceItem kAudioOutputChoices[] = {
    {"false", "Enabled (Cubeb)"},
    {"true", "Muted"},
};

constexpr ChoiceItem kMicChoices[] = {
    {"true", "Enabled (System Default Mic)"},
    {"false", "Disabled"},
};

// Palette: deep slate-charcoal with Mario Party warm gold and warm red accents.
constexpr ImVec4 kColBgWindow{0.075f, 0.086f, 0.118f, 1.0f};      // #13161E
constexpr ImVec4 kColBgSidebar{0.098f, 0.114f, 0.157f, 1.0f};     // #191D28
constexpr ImVec4 kColBgCard{0.125f, 0.149f, 0.204f, 1.0f};        // #202634
constexpr ImVec4 kColBgInput{0.157f, 0.184f, 0.251f, 1.0f};       // #282F40
constexpr ImVec4 kColBgInputHover{0.200f, 0.235f, 0.318f, 1.0f};  // #333C51
constexpr ImVec4 kColBorder{0.235f, 0.275f, 0.365f, 0.70f};
constexpr ImVec4 kColText{0.949f, 0.957f, 0.973f, 1.0f};          // #F2F4F8
constexpr ImVec4 kColTextMuted{0.596f, 0.635f, 0.722f, 1.0f};     // #98A2B8
constexpr ImVec4 kColGold{0.961f, 0.722f, 0.255f, 1.0f};          // #F5B841
constexpr ImVec4 kColGoldDim{0.961f, 0.722f, 0.255f, 0.16f};
constexpr ImVec4 kColRed{0.851f, 0.267f, 0.227f, 1.0f};           // #D9443A
constexpr ImVec4 kColRedHover{0.922f, 0.333f, 0.290f, 1.0f};      // #EB554A
constexpr ImVec4 kColRedActive{0.741f, 0.208f, 0.173f, 1.0f};     // #BD352C
constexpr ImVec4 kColGreen{0.275f, 0.780f, 0.490f, 1.0f};         // #46C77D

enum class Tab {
  Display = 0,
  Quality = 1,
  Audio = 2,
  Controls = 3,
};

const char *TabName(Tab tab) {
  switch (tab) {
    case Tab::Display: return "Display";
    case Tab::Quality: return "Quality";
    case Tab::Audio: return "Audio";
    case Tab::Controls: return "Controls";
  }
  return "";
}

const char *TabScreenshotName(Tab tab) {
  switch (tab) {
    case Tab::Display: return "01_display.bmp";
    case Tab::Quality: return "02_quality.bmp";
    case Tab::Audio: return "03_audio.bmp";
    case Tab::Controls: return "04_controls.bmp";
  }
  return "tab.bmp";
}

void ApplyStyle(float scale) {
  ImGuiStyle &style = ImGui::GetStyle();
  style = ImGuiStyle();
  ImGui::StyleColorsDark(&style);

  style.WindowPadding = ImVec2(0.0f, 0.0f);
  style.FramePadding = ImVec2(12.0f, 7.0f);
  style.ItemSpacing = ImVec2(10.0f, 10.0f);
  style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
  style.ScrollbarSize = 10.0f;
  style.WindowBorderSize = 0.0f;
  style.ChildBorderSize = 1.0f;
  style.PopupBorderSize = 1.0f;
  style.FrameBorderSize = 1.0f;
  style.WindowRounding = 0.0f;
  style.ChildRounding = 8.0f;
  style.FrameRounding = 6.0f;
  style.PopupRounding = 6.0f;
  style.ScrollbarRounding = 6.0f;
  style.GrabRounding = 6.0f;
  style.TabRounding = 6.0f;

  ImVec4 *c = style.Colors;
  c[ImGuiCol_WindowBg] = kColBgWindow;
  c[ImGuiCol_ChildBg] = kColBgCard;
  c[ImGuiCol_PopupBg] = ImVec4(0.118f, 0.141f, 0.192f, 0.98f);
  c[ImGuiCol_Border] = kColBorder;
  c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_Text] = kColText;
  c[ImGuiCol_TextDisabled] = kColTextMuted;
  c[ImGuiCol_FrameBg] = kColBgInput;
  c[ImGuiCol_FrameBgHovered] = kColBgInputHover;
  c[ImGuiCol_FrameBgActive] = ImVec4(0.235f, 0.278f, 0.376f, 1.0f);
  c[ImGuiCol_Button] = kColBgInput;
  c[ImGuiCol_ButtonHovered] = kColBgInputHover;
  c[ImGuiCol_ButtonActive] = ImVec4(0.247f, 0.290f, 0.388f, 1.0f);
  c[ImGuiCol_Header] = ImVec4(0.961f, 0.722f, 0.255f, 0.22f);
  c[ImGuiCol_HeaderHovered] = ImVec4(0.961f, 0.722f, 0.255f, 0.34f);
  c[ImGuiCol_HeaderActive] = ImVec4(0.961f, 0.722f, 0.255f, 0.45f);
  c[ImGuiCol_CheckMark] = kColGold;
  c[ImGuiCol_SliderGrab] = kColGold;
  c[ImGuiCol_SliderGrabActive] = ImVec4(1.0f, 0.80f, 0.38f, 1.0f);
  c[ImGuiCol_Separator] = ImVec4(0.235f, 0.275f, 0.365f, 0.55f);
  c[ImGuiCol_ScrollbarBg] = ImVec4(0.08f, 0.09f, 0.13f, 0.5f);
  c[ImGuiCol_ScrollbarGrab] = ImVec4(0.28f, 0.33f, 0.43f, 0.8f);
  c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.38f, 0.44f, 0.56f, 0.9f);
  c[ImGuiCol_ScrollbarGrabActive] = kColGold;
  c[ImGuiCol_NavCursor] = kColGold;
  c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.03f, 0.04f, 0.06f, 0.72f);

  style.ScaleAllSizes(scale);
  style.FontScaleDpi = scale;
}

template <std::size_t N>
void DrawChoiceRow(const char *label, const char *help, const char *id,
                   const ChoiceItem (&choices)[N], std::string &current_value,
                   ImFont *bold_font, float scale) {
  ImGui::PushID(id);
  const float avail_w = ImGui::GetContentRegionAvail().x;
  const float combo_w = std::clamp(avail_w * 0.50f, 220.0f * scale, 390.0f * scale);
  const float label_w = std::max(120.0f * scale, avail_w - combo_w - 16.0f * scale);

  const ImVec2 row_start = ImGui::GetCursorPos();

  ImGui::BeginGroup();
  if (bold_font)
    ImGui::PushFont(bold_font);
  ImGui::TextUnformatted(label);
  if (bold_font)
    ImGui::PopFont();
  ImGui::PushStyleColor(ImGuiCol_Text, kColTextMuted);
  ImGui::PushTextWrapPos(row_start.x + label_w);
  ImGui::TextUnformatted(help);
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  ImGui::EndGroup();
  const float left_bottom = ImGui::GetCursorPosY();

  ImGui::SetCursorPos(ImVec2(row_start.x + avail_w - combo_w, row_start.y + 2.0f * scale));
  ImGui::SetNextItemWidth(combo_w);

  const char *preview = choices[0].label;
  for (const ChoiceItem &c : choices) {
    if (current_value == c.value) {
      preview = c.label;
      break;
    }
  }

  if (ImGui::BeginCombo("##combo", preview, ImGuiComboFlags_HeightLarge)) {
    for (const ChoiceItem &c : choices) {
      const bool selected = (current_value == c.value);
      if (ImGui::Selectable(c.label, selected))
        current_value = c.value;
      if (selected)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  const float right_bottom = ImGui::GetCursorPosY();

  ImGui::SetCursorPosY(std::max(left_bottom, right_bottom) + 3.0f * scale);
  ImGui::Separator();
  ImGui::Dummy(ImVec2(0.0f, 1.0f * scale));
  ImGui::PopID();
}

void DrawBoolChoiceRow(const char *label, const char *help, const char *id,
                       const ChoiceItem (&choices)[2], bool &current_value,
                       ImFont *bold_font, float scale) {
  std::string str_val = current_value ? "true" : "false";
  DrawChoiceRow(label, help, id, choices, str_val, bold_font, scale);
  current_value = (str_val == "true");
}

void DrawPresetsBar(SettingsValues &settings, ImFont *bold_font, float scale) {
  const auto active = DetectPerformancePreset(settings);

  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.106f, 0.125f, 0.173f, 1.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * scale, 10.0f * scale));
  if (ImGui::BeginChild("##presets_box", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                            ImGuiChildFlags_AlwaysUseWindowPadding,
                        ImGuiWindowFlags_NoScrollbar)) {
    if (bold_font)
      ImGui::PushFont(bold_font);
    ImGui::TextColored(kColGold, "Performance Presets");
    if (bold_font)
      ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextColored(kColTextMuted, "— quick starting point; you can tweak any setting below");
    if (!active.has_value()) {
      ImGui::SameLine();
      ImGui::TextColored(kColGold, "(Custom)");
    }

    ImGui::Dummy(ImVec2(0.0f, 2.0f * scale));

    struct PresetDef {
      PerformancePreset id;
      const char *title;
      const char *desc;
    };
    constexpr PresetDef kPresets[] = {
        {PerformancePreset::LowEnd, "Low-end PC", "1x Native, No AA, 30 FPS, Async Skip"},
        {PerformancePreset::Balanced, "Balanced", "2x (720p), Default AA/AF, 60 FPS, Hybrid"},
        {PerformancePreset::High, "High", "4x (1440p), 4x MSAA, 16x AF, 60 FPS"},
    };

    const float gap = 10.0f * scale;
    const float btn_w = (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f;
    const float btn_h = 44.0f * scale;

    for (int i = 0; i < 3; ++i) {
      if (i > 0)
        ImGui::SameLine(0.0f, gap);
      const bool is_active = active.has_value() && *active == kPresets[i].id;
      ImGui::PushID(i);
      if (is_active) {
        ImGui::PushStyleColor(ImGuiCol_Button, kColGoldDim);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.961f, 0.722f, 0.255f, 0.26f));
        ImGui::PushStyleColor(ImGuiCol_Border, kColGold);
      } else {
        ImGui::PushStyleColor(ImGuiCol_Button, kColBgInput);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kColBgInputHover);
        ImGui::PushStyleColor(ImGuiCol_Border, kColBorder);
      }

      const ImVec2 p0 = ImGui::GetCursorScreenPos();
      if (ImGui::Button("##preset_btn", ImVec2(btn_w, btn_h)))
        ApplyPerformancePreset(settings, kPresets[i].id);

      ImDrawList *dl = ImGui::GetWindowDrawList();
      const ImU32 title_col = ImGui::ColorConvertFloat4ToU32(is_active ? kColGold : kColText);
      const ImU32 desc_col = ImGui::ColorConvertFloat4ToU32(kColTextMuted);
      if (bold_font)
        ImGui::PushFont(bold_font);
      dl->AddText(ImVec2(p0.x + 10.0f * scale, p0.y + 6.0f * scale), title_col, kPresets[i].title);
      if (bold_font)
        ImGui::PopFont();
      dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.82f,
                  ImVec2(p0.x + 10.0f * scale, p0.y + 24.0f * scale), desc_col, kPresets[i].desc);

      ImGui::PopStyleColor(3);
      ImGui::PopID();
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));
}

void DrawSectionHeader(const char *title, const char *subtitle, ImFont *heading_font, float scale) {
  if (heading_font)
    ImGui::PushFont(heading_font);
  ImGui::TextUnformatted(title);
  if (heading_font)
    ImGui::PopFont();
  ImGui::TextColored(kColTextMuted, "%s", subtitle);
  ImGui::Dummy(ImVec2(0.0f, 2.0f * scale));
  ImGui::Separator();
  ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));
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

}  // namespace

SettingsResult RunSettingsScreen(const std::filesystem::path &user_dir,
                                 const SettingsScreenOptions &options) {
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    std::fprintf(stderr, "[settings] SDL_InitSubSystem failed: %s\n", SDL_GetError());
    return SettingsResult::Error;
  }

  float display_scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
  if (display_scale <= 0.0f)
    display_scale = 1.0f;

  constexpr int kBaseWidth = 960;
  constexpr int kBaseHeight = 600;
  const int win_w = static_cast<int>(kBaseWidth * display_scale);
  const int win_h = static_cast<int>(kBaseHeight * display_scale);

  SDL_Window *window = SDL_CreateWindow(
      "Mario Party 7 Recompiled — Settings", win_w, win_h,
      SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  if (!window) {
    std::fprintf(stderr, "[settings] SDL_CreateWindow failed: %s\n", SDL_GetError());
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    return SettingsResult::Error;
  }
  SDL_SetWindowMinimumSize(window, static_cast<int>(760 * display_scale),
                           static_cast<int>(480 * display_scale));
  SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

  SDL_Renderer *renderer = SDL_CreateRenderer(window, nullptr);
  if (!renderer) {
    std::fprintf(stderr, "[settings] SDL_CreateRenderer failed: %s\n", SDL_GetError());
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    return SettingsResult::Error;
  }
  SDL_SetRenderVSync(renderer, 1);

  // Open already-connected gamepads in SDL enumeration order (same 4-port rule as window_sdl.cpp).
  std::vector<SDL_Gamepad *> pads;
  {
    int count = 0;
    if (SDL_JoystickID *ids = SDL_GetGamepads(&count)) {
      for (int i = 0; i < count && pads.size() < 4; ++i) {
        if (SDL_Gamepad *pad = SDL_OpenGamepad(ids[i]))
          pads.push_back(pad);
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

  // Load Segoe UI at runtime on Windows if available; fall back to ImGui's default font.
  ImFont *regular_font = nullptr;
  ImFont *bold_font = nullptr;
  ImFont *heading_font = nullptr;
  {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path reg_path = "C:/Windows/Fonts/segoeui.ttf";
    const fs::path bold_path = "C:/Windows/Fonts/segoeuib.ttf";
    if (fs::is_regular_file(reg_path, ec))
      regular_font = io.Fonts->AddFontFromFileTTF(reg_path.string().c_str(), 16.0f);
    if (fs::is_regular_file(bold_path, ec)) {
      bold_font = io.Fonts->AddFontFromFileTTF(bold_path.string().c_str(), 16.0f);
      heading_font = io.Fonts->AddFontFromFileTTF(bold_path.string().c_str(), 22.0f);
    }
    if (!regular_font)
      regular_font = io.Fonts->AddFontDefault();
    if (!bold_font)
      bold_font = regular_font;
    if (!heading_font)
      heading_font = bold_font;
  }

  ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
  ImGui_ImplSDLRenderer3_Init(renderer);

  SettingsValues settings = LoadSettingsFromUserDir(user_dir);
  Tab current_tab = Tab::Display;
  SettingsResult result = SettingsResult::Quit;
  bool running = true;
  bool request_play = false;
  bool request_quit_modal = false;
  std::string save_error;

  const bool auto_shots = !options.screenshot_dir.empty();
  int auto_tab_index = 0;
  int auto_warmup_frames = 0;

  while (running) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      ImGui_ImplSDL3_ProcessEvent(&event);
      switch (event.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
          result = SettingsResult::Quit;
          running = false;
          break;
        case SDL_EVENT_GAMEPAD_ADDED:
          if (pads.size() < 4) {
            const bool already_open = std::any_of(pads.begin(), pads.end(), [&](SDL_Gamepad *p) {
              return SDL_GetGamepadID(p) == event.gdevice.which;
            });
            if (!already_open) {
              if (SDL_Gamepad *pad = SDL_OpenGamepad(event.gdevice.which))
                pads.push_back(pad);
            }
          }
          break;
        case SDL_EVENT_GAMEPAD_REMOVED:
          pads.erase(std::remove_if(pads.begin(), pads.end(),
                                    [&](SDL_Gamepad *p) {
                                      if (SDL_GetGamepadID(p) != event.gdevice.which)
                                        return false;
                                      SDL_CloseGamepad(p);
                                      return true;
                                    }),
                     pads.end());
          break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
          if (event.gbutton.button == SDL_GAMEPAD_BUTTON_START) {
            request_play = true;
          } else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST) {
            if (!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
              request_quit_modal = true;
          }
          break;
        case SDL_EVENT_KEY_DOWN:
          if (!event.key.repeat) {
            if ((event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) &&
                !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
              request_play = true;
            } else if (event.key.key == SDLK_ESCAPE &&
                       !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
              request_quit_modal = true;
            }
          }
          break;
        default:
          break;
      }
    }

    if (auto_shots)
      current_tab = static_cast<Tab>(auto_tab_index);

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

    const float footer_h = 76.0f * display_scale;
    const float sidebar_w = 212.0f * display_scale;
    const float body_h = std::max(100.0f * display_scale, vp->Size.y - footer_h);

    // Left sidebar
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kColBgSidebar);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * display_scale, 18.0f * display_scale));
    ImGui::BeginChild("##sidebar", ImVec2(sidebar_w, body_h),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar);
    {
      // Brand badge
      ImDrawList *dl = ImGui::GetWindowDrawList();
      const ImVec2 top = ImGui::GetCursorScreenPos();
      dl->AddRectFilled(ImVec2(top.x, top.y + 2.0f * display_scale),
                        ImVec2(top.x + 4.0f * display_scale, top.y + 42.0f * display_scale),
                        ImGui::ColorConvertFloat4ToU32(kColGold), 2.0f * display_scale);

      ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 12.0f * display_scale);
      ImGui::BeginGroup();
      if (bold_font)
        ImGui::PushFont(bold_font);
      ImGui::TextUnformatted("MARIO PARTY 7");
      ImGui::TextColored(kColGold, "RECOMPILED");
      if (bold_font)
        ImGui::PopFont();
      ImGui::EndGroup();

      ImGui::Dummy(ImVec2(0.0f, 14.0f * display_scale));
      ImGui::Separator();
      ImGui::Dummy(ImVec2(0.0f, 10.0f * display_scale));

      for (int t = 0; t < 4; ++t) {
        const Tab tab = static_cast<Tab>(t);
        const bool selected = (current_tab == tab);
        ImGui::PushID(t);
        if (selected) {
          ImGui::PushStyleColor(ImGuiCol_Button, kColGoldDim);
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.961f, 0.722f, 0.255f, 0.24f));
          ImGui::PushStyleColor(ImGuiCol_Text, kColGold);
          ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.961f, 0.722f, 0.255f, 0.45f));
        } else {
          ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1, 1, 1, 0.06f));
          ImGui::PushStyleColor(ImGuiCol_Text, kColText);
          ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        }
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.08f, 0.5f));
        if (selected && bold_font)
          ImGui::PushFont(bold_font);
        const ImVec2 btn_p = ImGui::GetCursorScreenPos();
        const float btn_h = 38.0f * display_scale;
        if (ImGui::Button(TabName(tab), ImVec2(-1.0f, btn_h)))
          current_tab = tab;
        if (selected) {
          dl->AddRectFilled(
              ImVec2(btn_p.x, btn_p.y + 6.0f * display_scale),
              ImVec2(btn_p.x + 3.5f * display_scale, btn_p.y + btn_h - 6.0f * display_scale),
              ImGui::ColorConvertFloat4ToU32(kColGold), 2.0f * display_scale);
        }
        if (selected && bold_font)
          ImGui::PopFont();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        ImGui::PopID();
      }

      if (!options.version.empty()) {
        const float bottom_y = body_h - 34.0f * display_scale;
        if (ImGui::GetCursorPosY() < bottom_y)
          ImGui::SetCursorPosY(bottom_y);
        ImGui::TextColored(kColTextMuted, "Version %s", options.version.c_str());
      }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // Right content pane
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kColBgWindow);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * display_scale, 16.0f * display_scale));
    ImGui::BeginChild("##content", ImVec2(0.0f, body_h), ImGuiChildFlags_AlwaysUseWindowPadding);
    {
      if (current_tab == Tab::Display) {
        DrawPresetsBar(settings, bold_font, display_scale);
        DrawSectionHeader("Display", "Graphics backend, resolution, windowing and frame pacing.",
                          heading_font, display_scale);
        DrawChoiceRow("Graphics Backend",
                      "Vulkan is the default; try Direct3D 12 or Direct3D 11 if you see problems.",
                      "backend", kBackendChoices, settings.backend, bold_font, display_scale);
        DrawChoiceRow("Internal Resolution",
                      "Internal GameCube EFB rendering scale, independent of window size.",
                      "resolution", kResolutionChoices, settings.resolution, bold_font, display_scale);
        DrawBoolChoiceRow("Display Mode",
                          "Start in fullscreen or a resizable window. Press F11 in-game to toggle.",
                          "fullscreen", kDisplayModeChoices, settings.fullscreen, bold_font, display_scale);
        DrawChoiceRow("Aspect Ratio",
                      "16:9 Widescreen patches the game to show more of the scene. Netplay always uses 4:3.",
                      "aspect", kAspectChoices, settings.aspect_ratio, bold_font, display_scale);
        DrawBoolChoiceRow("VSync",
                          "Off gives lowest input lag and works with VRR (FreeSync / G-Sync). On removes tearing.",
                          "vsync", kVsyncChoices, settings.vsync, bold_font, display_scale);
        {
          std::string cap_str = settings.frame_rate_cap == 30 ? "30" : "60";
          DrawChoiceRow("Frame Rate Cap",
                        "60 FPS is native speed. 30 FPS lowers GPU/CPU load on low-end PCs and handhelds.",
                        "frame_cap", kFrameCapChoices, cap_str, bold_font, display_scale);
          settings.frame_rate_cap = (cap_str == "30") ? 30 : 60;
        }
        ImGui::Checkbox("Show FPS in Window Title", &settings.show_fps_in_title);
        ImGui::SameLine();
        ImGui::TextColored(kColTextMuted, "(displayed in the title bar when windowed)");
        ImGui::Dummy(ImVec2(0.0f, 10.0f * display_scale));
      } else if (current_tab == Tab::Quality) {
        DrawPresetsBar(settings, bold_font, display_scale);
        DrawSectionHeader("Quality", "Image sharpening, anti-aliasing and shader compilation.",
                          heading_font, display_scale);
        DrawChoiceRow("Anti-Aliasing",
                      "Smooths jagged edges. MSAA is cheaper; SSAA also smooths textures at higher GPU cost.",
                      "aa", kAaChoices, settings.antialiasing, bold_font, display_scale);
        DrawChoiceRow("Anisotropic Filtering",
                      "Keeps floor and board textures sharp at steep angles. Very cheap on modern GPUs.",
                      "af", kAfChoices, settings.anisotropic_filtering, bold_font, display_scale);
        DrawChoiceRow("Output Scaling Filter",
                      "Sharp Bilinear suits 1x/2x resolution; Area Sampling is best when supersampling.",
                      "scaling", kScalingChoices, settings.scaling_filter, bold_font, display_scale);
        DrawChoiceRow("Shader Compilation",
                      "Hybrid UberShaders avoids pop-in on desktop GPUs; Async Skip reduces stutter on iGPUs.",
                      "shader", kShaderChoices, settings.shader_mode, bold_font, display_scale);
      } else if (current_tab == Tab::Audio) {
        DrawSectionHeader("Audio", "Audio output, master volume and GameCube Microphone (Slot B).",
                          heading_font, display_scale);

        // Master Volume slider row
        {
          ImGui::PushID("audio_volume");
          const float avail_w = ImGui::GetContentRegionAvail().x;
          const float ctrl_w = std::clamp(avail_w * 0.50f, 220.0f * display_scale, 390.0f * display_scale);
          const float label_w = std::max(120.0f * display_scale, avail_w - ctrl_w - 16.0f * display_scale);
          const ImVec2 row_start = ImGui::GetCursorPos();

          ImGui::BeginGroup();
          if (bold_font)
            ImGui::PushFont(bold_font);
          ImGui::TextUnformatted("Master Volume");
          if (bold_font)
            ImGui::PopFont();
          ImGui::PushStyleColor(ImGuiCol_Text, kColTextMuted);
          ImGui::PushTextWrapPos(row_start.x + label_w);
          ImGui::TextUnformatted("Overall game audio level (0 to 100%). Command-line --volume overrides this.");
          ImGui::PopTextWrapPos();
          ImGui::PopStyleColor();
          ImGui::EndGroup();
          const float left_bottom = ImGui::GetCursorPosY();

          ImGui::SetCursorPos(ImVec2(row_start.x + avail_w - ctrl_w, row_start.y + 2.0f * display_scale));
          ImGui::SetNextItemWidth(ctrl_w);
          ImGui::SliderInt("##volume_slider", &settings.audio_volume, 0, 100, "%d%%");
          settings.audio_volume = std::clamp(settings.audio_volume, 0, 100);
          const float right_bottom = ImGui::GetCursorPosY();

          ImGui::SetCursorPosY(std::max(left_bottom, right_bottom) + 3.0f * display_scale);
          ImGui::Separator();
          ImGui::Dummy(ImVec2(0.0f, 1.0f * display_scale));
          ImGui::PopID();
        }

        DrawBoolChoiceRow("Audio Output",
                          "Enable or mute game audio output. Command-line --mute overrides this.",
                          "audio_mute", kAudioOutputChoices, settings.audio_mute, bold_font, display_scale);
        DrawBoolChoiceRow("GameCube Microphone (Slot B)",
                          "Uses your system's default microphone via Cubeb. Hold Back/Select, L1 (gamepad), or M (keyboard) to talk.",
                          "audio_mic", kMicChoices, settings.audio_microphone, bold_font, display_scale);
      } else if (current_tab == Tab::Controls) {
        DrawSectionHeader("Controls",
                          "Connected gamepads are assigned to GameCube ports 1-4 in connection order.",
                          heading_font, display_scale);

        for (int port = 0; port < 4; ++port) {
          ImGui::PushID(port);
          ImGui::PushStyleColor(ImGuiCol_ChildBg, kColBgCard);
          ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * display_scale, 10.0f * display_scale));
          if (ImGui::BeginChild("##port_card", ImVec2(0.0f, 48.0f * display_scale),
                                ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
            if (bold_font)
              ImGui::PushFont(bold_font);
            ImGui::Text("Port %d", port + 1);
            if (bold_font)
              ImGui::PopFont();
            ImGui::SameLine(96.0f * display_scale);

            if (port < static_cast<int>(pads.size())) {
              const char *name = SDL_GetGamepadName(pads[port]);
              ImGui::TextUnformatted(name && *name ? name : "Gamepad");
              ImGui::SameLine(ImGui::GetContentRegionAvail().x - 76.0f * display_scale);
              ImGui::TextColored(kColGreen, "Connected");
            } else if (port == 0 && pads.empty()) {
              ImGui::TextUnformatted("Keyboard (fallback when no gamepad is connected)");
              ImGui::SameLine(ImGui::GetContentRegionAvail().x - 76.0f * display_scale);
              ImGui::TextColored(kColGold, "Keyboard");
            } else {
              ImGui::TextColored(kColTextMuted, "Not Connected");
            }
          }
          ImGui::EndChild();
          ImGui::PopStyleVar();
          ImGui::PopStyleColor();
          ImGui::Dummy(ImVec2(0.0f, 2.0f * display_scale));
          ImGui::PopID();
        }

        ImGui::Dummy(ImVec2(0.0f, 8.0f * display_scale));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.106f, 0.125f, 0.173f, 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * display_scale, 12.0f * display_scale));
        if (ImGui::BeginChild("##bindings_card", ImVec2(0.0f, 0.0f),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                  ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_NoScrollbar)) {
          if (bold_font)
            ImGui::PushFont(bold_font);
          ImGui::TextColored(kColGold, "Default In-Game Controls");
          if (bold_font)
            ImGui::PopFont();
          ImGui::TextColored(kColTextMuted,
                             "Gamepad: A/B/X/Y = GC A/B/X/Y  |  RB = Z  |  LT/RT = L/R  |  Back/LB = Mic");
          ImGui::TextColored(kColTextMuted,
                             "Keyboard: WASD/Arrows = Stick  |  IJKL = C-Stick  |  Z/X/C/V = A/B/X/Y  |  Enter = Start");
          ImGui::TextColored(kColTextMuted,
                             "          Q/E = L/R  |  L-Shift = Z  |  T/F/G/H = D-Pad  |  M = Mic  |  F11 Fullscreen  |  F12 Shot");
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
      }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // Bottom action bar
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kColBgSidebar);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * display_scale, 10.0f * display_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f * display_scale, 5.0f * display_scale));
    ImGui::BeginChild("##footer", ImVec2(0.0f, footer_h),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar);
    {
      // Top border line
      ImDrawList *dl = ImGui::GetWindowDrawList();
      const ImVec2 fp = ImGui::GetWindowPos();
      dl->AddLine(fp, ImVec2(fp.x + vp->Size.x, fp.y),
                  ImGui::ColorConvertFloat4ToU32(kColBorder), 1.0f);

      ImGui::BeginGroup();
      ImGui::Checkbox("Show this screen at startup", &settings.settings_at_start);
      if (!save_error.empty()) {
        ImGui::TextColored(kColRed, "%s", save_error.c_str());
      } else {
        ImGui::TextColored(kColTextMuted,
                           "Arrows/D-Pad: Navigate   Space/A: Toggle   Enter/Start: Play   Esc/B: Quit");
      }
      ImGui::EndGroup();

      const float btn_h = 38.0f * display_scale;
      const float restore_w = 148.0f * display_scale;
      const float quit_w = 92.0f * display_scale;
      const float play_w = 128.0f * display_scale;
      const float gap = 10.0f * display_scale;
      const float right_total = restore_w + quit_w + play_w + gap * 2.0f;
      const float right_x = vp->Size.x - right_total - 18.0f * display_scale;

      ImGui::SetCursorPos(ImVec2(std::max(right_x, 380.0f * display_scale),
                                 (footer_h - btn_h) * 0.5f));
      if (ImGui::Button("Restore defaults", ImVec2(restore_w, btn_h))) {
        settings = DefaultSettingsValues();
        save_error.clear();
      }
      ImGui::SameLine(0.0f, gap);
      if (ImGui::Button("Quit", ImVec2(quit_w, btn_h))) {
        result = SettingsResult::Quit;
        running = false;
      }
      ImGui::SameLine(0.0f, gap);

      ImGui::PushStyleColor(ImGuiCol_Button, kColRed);
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kColRedHover);
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, kColRedActive);
      ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 0.55f, 0.50f, 0.35f));
      if (bold_font)
        ImGui::PushFont(bold_font);
      if (ImGui::Button("Play", ImVec2(play_w, btn_h)))
        request_play = true;
      if (bold_font)
        ImGui::PopFont();
      ImGui::PopStyleColor(4);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

    // Quit confirmation modal (from Esc / Gamepad B)
    if (request_quit_modal) {
      ImGui::OpenPopup("Quit Mario Party 7?");
      request_quit_modal = false;
    }
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * display_scale, 18.0f * display_scale));
    if (ImGui::BeginPopupModal("Quit Mario Party 7?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
      ImGui::TextUnformatted("Exit without launching Mario Party 7?");
      ImGui::Dummy(ImVec2(0.0f, 10.0f * display_scale));
      if (ImGui::Button("Cancel", ImVec2(110.0f * display_scale, 34.0f * display_scale)))
        ImGui::CloseCurrentPopup();
      ImGui::SameLine();
      ImGui::PushStyleColor(ImGuiCol_Button, kColRed);
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kColRedHover);
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, kColRedActive);
      if (ImGui::Button("Quit", ImVec2(110.0f * display_scale, 34.0f * display_scale))) {
        result = SettingsResult::Quit;
        running = false;
        ImGui::CloseCurrentPopup();
      }
      ImGui::PopStyleColor(3);
      ImGui::EndPopup();
    }
    ImGui::PopStyleVar();

    ImGui::End();

    if (request_play) {
      request_play = false;
      std::string err;
      if (SaveSettingsToUserDir(user_dir, settings, &err)) {
        result = SettingsResult::Play;
        running = false;
      } else {
        save_error = "Could not save config.ini: " + err;
      }
    }

    ImGui::Render();
    SDL_SetRenderDrawColor(renderer, 19, 22, 30, 255);
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);

    if (auto_shots && running) {
      // Wait 2 frames per tab so fonts/layout settle completely before capturing.
      if (++auto_warmup_frames >= 2) {
        const std::filesystem::path shot_path =
            options.screenshot_dir / TabScreenshotName(static_cast<Tab>(auto_tab_index));
        SaveRendererScreenshot(renderer, shot_path);
        auto_warmup_frames = 0;
        ++auto_tab_index;
        if (auto_tab_index >= 4)
          request_play = true;
      }
    }

    SDL_RenderPresent(renderer);
  }

  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();

  for (SDL_Gamepad *pad : pads)
    SDL_CloseGamepad(pad);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);

  return result;
}

}  // namespace gp7
