#include "compile_ui.hpp"
#include "settings_widgets.hpp"

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace gp7 {
namespace {

ImU32 Col32(const ImVec4 &c) { return ImGui::ColorConvertFloat4ToU32(c); }

ImVec2 MeasureText(ImFont *font, float size, const char *text) {
  return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
}

}  // namespace

CompileResult RunCompileScreen(PackManager &pack_manager, const CompileScreenOptions &options) {
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    std::fprintf(stderr, "[compile] SDL_InitSubSystem failed: %s\n", SDL_GetError());
    return CompileResult::Error;
  }

  float display_scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
  if (display_scale <= 0.0f)
    display_scale = 1.0f;

  constexpr int kBaseWidth = 760;
  constexpr int kBaseHeight = 500;
  const int win_w = (options.window_width > 0)
      ? options.window_width
      : static_cast<int>(kBaseWidth * display_scale);
  const int win_h = (options.window_height > 0)
      ? options.window_height
      : static_cast<int>(kBaseHeight * display_scale);

  const char *title = options.netplay
      ? "Mario Party 7 Recompiled \xE2\x80\x94 Compiling for Multiplayer"
      : "Mario Party 7 Recompiled \xE2\x80\x94 Compiling";

  SDL_Window *window = SDL_CreateWindow(
      title, win_w, win_h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  if (!window) {
    std::fprintf(stderr, "[compile] SDL_CreateWindow failed: %s\n", SDL_GetError());
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    return CompileResult::Error;
  }
  SDL_SetWindowMinimumSize(window, static_cast<int>(600 * display_scale),
                           static_cast<int>(420 * display_scale));
  SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

  SDL_Renderer *renderer = SDL_CreateRenderer(window, nullptr);
  if (!renderer) {
    std::fprintf(stderr, "[compile] SDL_CreateRenderer failed: %s\n", SDL_GetError());
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    return CompileResult::Error;
  }
  SDL_SetRenderVSync(renderer, 1);
  SDL_Texture *logo = ui::LoadLogo(renderer, static_cast<int>(220.0f * display_scale));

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

  ui::ApplyStyle(display_scale);
  const UiFonts fonts = ui::LoadFonts(io);

  const bool sdl_ok = ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
  const bool ren_ok = sdl_ok && ImGui_ImplSDLRenderer3_Init(renderer);
  if (!sdl_ok || !ren_ok) {
    if (ren_ok) ImGui_ImplSDLRenderer3_Shutdown();
    if (sdl_ok) ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    if (logo) SDL_DestroyTexture(logo);
    for (SDL_Gamepad *pad : pads) SDL_CloseGamepad(pad);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    return CompileResult::Error;
  }

  pack_manager.SetMode(PackManager::Mode::Full);
  pack_manager.Start();

  const Uint64 start_ms = SDL_GetTicks();
  int shot_warmup = 0;
  bool shot_saved = false;
  CompileResult result = CompileResult::Quit;
  bool running = true;

  while (running) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      ImGui_ImplSDL3_ProcessEvent(&event);
      switch (event.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
          result = CompileResult::Quit;
          running = false;
          break;
        case SDL_EVENT_GAMEPAD_ADDED:
          if (pads.size() < 4) {
            const bool exists = std::any_of(pads.begin(), pads.end(), [&](SDL_Gamepad *p) {
              return SDL_GetGamepadID(p) == event.gdevice.which;
            });
            if (!exists) {
              if (SDL_Gamepad *pad = SDL_OpenGamepad(event.gdevice.which))
                pads.push_back(pad);
            }
          }
          break;
        case SDL_EVENT_GAMEPAD_REMOVED:
          pads.erase(std::remove_if(pads.begin(), pads.end(), [&](SDL_Gamepad *p) {
                       if (SDL_GetGamepadID(p) != event.gdevice.which)
                         return false;
                       SDL_CloseGamepad(p);
                       return true;
                     }),
                     pads.end());
          break;
        case SDL_EVENT_KEY_DOWN:
          if (!event.key.repeat && event.key.key == SDLK_ESCAPE) {
            result = CompileResult::Quit;
            running = false;
          }
          break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
          if (event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST) {
            result = CompileResult::Quit;
            running = false;
          }
          break;
        default:
          break;
      }
    }

    const PackManager::Progress prog = pack_manager.GetProgress();
    const bool has_failed = (prog.exited && !prog.ready) || (prog.ready && prog.failed_count > 0);
    const bool all_done = prog.ready && prog.failed_count == 0;
    if (all_done && options.screenshot_path.empty()) {
      result = CompileResult::Ready;
      running = false;
    }

    const int total = prog.total > 0 ? prog.total : options.initial_status.total;
    const int done = prog.total > 0 ? prog.done : options.initial_status.ready;
    const int eta = prog.eta_seconds >= 0 ? prog.eta_seconds : options.initial_status.eta_full;
    const float frac = total > 0 ? std::clamp(static_cast<float>(done) / static_cast<float>(total), 0.0f, 1.0f) : 0.0f;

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

    ImGui::Begin("##compile_root", nullptr, kRootFlags);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float s = display_scale;

    const float card_w = std::min(620.0f * s, vp->Size.x - 48.0f * s);
    const float card_pad_x = 28.0f * s;
    const float card_pad_y = 24.0f * s;
    const float inner_w = card_w - card_pad_x * 2.0f;

    const char *heading = has_failed
        ? "Some parts could not be compiled"
        : (options.netplay ? "Compiling for Multiplayer" : "Compiling Game Parts");
    const char *subtitle = has_failed
        ? "Check your free disk space or run setup again."
        : (options.netplay
               ? "Online multiplayer needs all boards and minigames ready so every PC stays in sync."
               : "Finishing the remaining boards and minigames. You only wait for this once.");

    const float head_sz = fonts.heading->LegacySize * 0.85f;
    const float sub_sz = ImGui::GetFontSize() * 0.92f;
    const ImVec2 head_rect = fonts.heading->CalcTextSizeA(head_sz, inner_w, inner_w, heading);
    const ImVec2 sub_rect = fonts.regular->CalcTextSizeA(sub_sz, inner_w, inner_w, subtitle);

    std::string count_text = total > 0
        ? (std::to_string(done) + " of " + std::to_string(total) + " parts ready")
        : "Checking remaining parts...";
    std::string eta_text = has_failed
        ? ""
        : (eta >= 0 ? (FormatApproxTime(eta) + " left") : "Estimating time...");

    std::string fail_text;
    std::string log_text;
    if (has_failed) {
      if (prog.failed_count == 1)
        fail_text = "1 part failed to compile.";
      else if (prog.failed_count > 1)
        fail_text = std::to_string(prog.failed_count) + " parts failed to compile.";
      else
        fail_text = "The compiler stopped before finishing.";
      if (!options.log_path.empty()) {
        const std::u8string log_path = options.log_path.u8string();  // ImGui wants UTF-8
        log_text = "Log: " + std::string(log_path.begin(), log_path.end());
      }
    }

    const float fail_sz = ImGui::GetFontSize() * 0.92f;
    const float log_sz = fonts.small_reg->LegacySize;
    const ImVec2 fail_rect = fail_text.empty()
        ? ImVec2(0, 0)
        : fonts.semibold->CalcTextSizeA(fail_sz, inner_w, inner_w, fail_text.c_str());
    const ImVec2 log_rect = log_text.empty()
        ? ImVec2(0, 0)
        : fonts.small_reg->CalcTextSizeA(log_sz, inner_w, inner_w, log_text.c_str());

    const float bar_h = 12.0f * s;
    const float status_sz = ImGui::GetFontSize() * 0.94f;
    const float btn_h = 38.0f * s;

    float card_h = card_pad_y + head_rect.y + 8.0f * s + sub_rect.y + 22.0f * s +
                   bar_h + 12.0f * s + status_sz + 24.0f * s + btn_h + card_pad_y;
    if (has_failed) {
      card_h += 10.0f * s + fail_rect.y;
      if (!log_text.empty())
        card_h += 6.0f * s + log_rect.y;
    }

    const float logo_h = logo ? static_cast<float>(logo->h) : 0.0f;
    const float logo_gap = logo ? 18.0f * s : 0.0f;
    const float total_h = logo_h + logo_gap + card_h;
    const float top_y = std::max(18.0f * s, (vp->Size.y - total_h) * 0.5f - 8.0f * s);
    const float card_x = std::floor((vp->Size.x - card_w) * 0.5f);
    float y = top_y;

    if (logo) {
      const ImVec2 lp0(std::floor((vp->Size.x - static_cast<float>(logo->w)) * 0.5f), std::floor(y));
      dl->AddImage(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(logo)), lp0,
                   ImVec2(lp0.x + logo->w, lp0.y + logo->h));
      y += logo_h + logo_gap;
    }

    const ImVec2 cp0(card_x, std::floor(y));
    const ImVec2 cp1(card_x + card_w, std::floor(y + card_h));
    const float rounding = 12.0f * s;
    dl->AddRectFilled(cp0, cp1, Col32(kColBgCard), rounding);
    dl->AddRect(cp0, cp1, Col32(kColDivider), rounding, 0, 1.0f);

    float cy = cp0.y + card_pad_y;
    const float cx = cp0.x + card_pad_x;

    dl->AddText(fonts.heading, head_sz, ImVec2(cx, cy), Col32(kColText), heading, nullptr, inner_w);
    cy += head_rect.y + 8.0f * s;

    dl->AddText(fonts.regular, sub_sz, ImVec2(cx, cy), Col32(kColTextMuted), subtitle, nullptr, inner_w);
    cy += sub_rect.y + 22.0f * s;

    // Progress bar
    const ImVec2 bp0(cx, cy);
    const ImVec2 bp1(cx + inner_w, cy + bar_h);
    dl->AddRectFilled(bp0, bp1, Col32(kColDivider), bar_h * 0.5f);
    if (frac > 0.0f) {
      const float fill_w = std::max(bar_h, inner_w * frac);
      dl->AddRectFilled(bp0, ImVec2(std::min(bp1.x, bp0.x + fill_w), bp1.y),
                        Col32(has_failed ? kColError : kColAccent), bar_h * 0.5f);
    }
    cy += bar_h + 12.0f * s;

    // Status row under the bar: parts count on the left, time remaining on the right.
    dl->AddText(fonts.semibold, status_sz, ImVec2(cx, cy), Col32(kColText), count_text.c_str());
    if (!eta_text.empty()) {
      const ImVec2 eta_sz = MeasureText(fonts.regular, status_sz, eta_text.c_str());
      const ImVec2 cnt_sz = MeasureText(fonts.semibold, status_sz, count_text.c_str());
      if (cx + cnt_sz.x + 12.0f * s + eta_sz.x <= cx + inner_w) {
        dl->AddText(fonts.regular, status_sz, ImVec2(cx + inner_w - eta_sz.x, cy),
                    Col32(kColTextMuted), eta_text.c_str());
      }
    }
    cy += status_sz;

    if (has_failed) {
      cy += 10.0f * s;
      dl->AddText(fonts.semibold, fail_sz, ImVec2(cx, cy), Col32(kColError), fail_text.c_str(),
                  nullptr, inner_w);
      cy += fail_rect.y;
      if (!log_text.empty()) {
        cy += 6.0f * s;
        dl->AddText(fonts.small_reg, log_sz, ImVec2(cx, cy), Col32(kColTextMuted),
                    log_text.c_str(), nullptr, inner_w);
        cy += log_rect.y;
      }
    }

    // Buttons row
    const float btn_y = cp1.y - card_pad_y - btn_h;
    const float gap = 10.0f * s;
    if (has_failed) {
      const float try_w = 122.0f * s;
      const float anyway_w = 136.0f * s;
      const float quit_w = 92.0f * s;
      float bx = cx;
      ImGui::SetCursorScreenPos(ImVec2(bx, btn_y));
      if (ui::PillButton("Try again", ImVec2(try_w, btn_h), true, fonts, s))
        pack_manager.Restart(PackManager::Mode::Full);
      bx += try_w + gap;
      if (!options.netplay) {
        ImGui::SetCursorScreenPos(ImVec2(bx, btn_y));
        if (ui::PillButton("Start anyway", ImVec2(anyway_w, btn_h), false, fonts, s)) {
          result = CompileResult::StartNow;
          running = false;
        }
        bx += anyway_w + gap;
      }
      ImGui::SetCursorScreenPos(ImVec2(cx + inner_w - quit_w, btn_y));
      if (ui::PillButton("Quit", ImVec2(quit_w, btn_h), false, fonts, s)) {
        result = CompileResult::Quit;
        running = false;
      }
    } else {
      const float start_w = 126.0f * s;
      const float quit_w = 92.0f * s;
      if (!options.netplay) {
        ImGui::SetCursorScreenPos(ImVec2(cx, btn_y));
        if (ui::PillButton("Start now", ImVec2(start_w, btn_h), true, fonts, s)) {
          result = CompileResult::StartNow;
          running = false;
        }
      }
      ImGui::SetCursorScreenPos(ImVec2(cx + inner_w - quit_w, btn_y));
      if (ui::PillButton("Quit", ImVec2(quit_w, btn_h), false, fonts, s)) {
        result = CompileResult::Quit;
        running = false;
      }
    }

    // Bottom hint
    const char *hint = "Arrows/D-Pad: Navigate  \u2022  Enter/A: Select  \u2022  Esc/B: Quit";
    const float h_sz = fonts.small_reg->LegacySize;
    const ImVec2 h_rect = MeasureText(fonts.small_reg, h_sz, hint);
    dl->AddText(fonts.small_reg, h_sz,
                ImVec2(std::floor((vp->Size.x - h_rect.x) * 0.5f),
                       std::min(vp->Size.y - h_rect.y - 12.0f * s, cp1.y + 14.0f * s)),
                Col32(kColTextDim), hint);

    ImGui::End();

    ImGui::Render();
    SDL_SetRenderDrawColor(renderer, 18, 19, 22, 255);
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);

    if (!options.screenshot_path.empty() && !shot_saved) {
      const bool ready_for_shot =
          (!options.screenshot_wait_failed || has_failed) &&
          (static_cast<int>(SDL_GetTicks() - start_ms) >= options.screenshot_after_ms);
      if (ready_for_shot && ++shot_warmup >= 2) {
        ui::SaveScreenshot(renderer, options.screenshot_path);
        shot_saved = true;
        result = all_done ? CompileResult::Ready : CompileResult::Quit;
        running = false;
      }
    }

    SDL_RenderPresent(renderer);
  }

  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  if (logo)
    SDL_DestroyTexture(logo);
  for (SDL_Gamepad *pad : pads)
    SDL_CloseGamepad(pad);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);

  return result;
}

}  // namespace gp7
