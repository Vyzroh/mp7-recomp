// A desktop window for the native host (SDL3): the surface the renderer draws
// into, and controllers. Gamepads go to ports 1-4 in the order they were
// connected; the keyboard plays port 1 while no gamepad is there.
#pragma once

#include <memory>
#include <string>

#include "InputCommon/GCPadStatus.h"

namespace gp7 {

class Window {
public:
  // Nullptr, with a line on stderr, if SDL or the window can't start.
  static std::unique_ptr<Window> Open(const std::string &title, int width, int height);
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
};

} // namespace gp7
