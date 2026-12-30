// A desktop window for the native host (SDL3): the surface the renderer draws
// into, and controllers. Gamepads go to ports 1-4 in the order they were
// connected and keep their port until they disconnect; the keyboard plays port 1 while
// no gamepad is there.
#pragma once

#include <memory>
#include <optional>
#include <string>

#include "InputCommon/GCPadStatus.h"
#include "controls_config.hpp"
#include "party_input.hpp"

namespace gp7 {

class Window {
public:
  // Nullptr, with a line on stderr, if SDL or the window can't start.
  // `controls` is the key and gamepad layout (config.ini [Controls]); the defaults if omitted.
  // When `party_mode` is true, up to 8 controllers share the 4 GameCube ports (2 per port).
  // If `initial_party_seats` is provided, those seat assignments are applied directly (skipping
  // disconnected IDs) and the standalone team lobby window is skipped.
  static std::unique_ptr<Window> Open(
      const std::string &title, int width, int height, bool fullscreen = false,
      const ControlBindings &controls = DefaultControlBindings(), bool party_mode = false,
      bool party_lobby = true,
      const std::optional<party::Seats> &initial_party_seats = std::nullopt);
  virtual ~Window() = default;

  // The native handle for the renderer (an HWND on Windows), and its kind:
  // "win32", "x11", "wayland" or "cocoa".
  virtual void *NativeHandle() = 0;
  virtual void *DisplayConnection() = 0;
  virtual std::string Kind() = 0;

  // Handles the window's events; false once the window was closed.
  // Call on the thread that opened it.
  virtual bool Pump() = 0;
  // The state of a GameCube controller on `port` (0-3), from the last Pump.
  virtual GCPadStatus Pad(int port) = 0;
  // The game's rumble motor for `port` (the pad on that port; none on the keyboard).
  virtual void Rumble(int port, bool on) = 0;
  // The microphone's talk button on any pad or the keyboard (default: Back or the left
  // bumper on a pad, M on the keyboard).
  virtual bool MicButton() = 0;
  // F11 (handled inside Pump) toggles fullscreen; F12 asks for a screenshot; F10
  // toggles the FPS and frame-pacing overlay; F1-F8 load save-state slots 1-8 and
  // Shift+F1-F8 save them.
  virtual void SetTitle(const std::string &title) = 0;
  virtual bool TakeScreenshotRequest() = 0;  // true once per F12 press
  virtual bool TakeOverlayToggle() = 0;      // true once per F10 press
  virtual bool TakeResized() = 0;            // true once after a size or fullscreen change
  virtual bool TakeEscapePressed() { return false; }  // true once per Esc press
  virtual bool IsMinimized() const { return false; }
  // True when minimized or when the window was moved/resized/exposed within the last 2 s.
  virtual bool IsWatchdogSuppressed() const { return IsMinimized(); }
  virtual void ShowErrorMessage(const std::string &, const std::string &) {}
  struct StateSlotRequest {
    int slot = 0;     // 1..8, or 0 for none
    bool save = false;
  };
  virtual StateSlotRequest TakeStateSlotRequest() { return {}; }
};

} // namespace gp7
