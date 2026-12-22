#pragma once

// Every exit code MP7NativeHost returns. All but 0 and 9 are the numbers the launcher
// explains in recomplauncher.json "exit_codes", and that table has no others
// (tests/test_native_host_startup.py checks both ways). kExitAlert has no launcher message:
// only headless runs (tests, batches) return it; with --window an alert in an otherwise
// clean run is logged and the exit code is 0.
namespace gp7 {

enum ExitCode : int {
  kExitOk = 0,
  kExitCouldNotStart = 1,    // usage error, bad flag/config value, window/video/other failure
  kExitBadGame = 2,          // game files missing or failing validation
  kExitNativeCodeMissing = 3,  // the native module or overlay library doesn't load or fit
  kExitNativeMiss = 4,       // run time: the guest reached code that isn't recompiled
  kExitStartAtNotReached = 5,  // closed before --start-at's target
  kExitAlert = 9,            // an [alert] in an otherwise clean headless run (0 with --window)
  kExitNetUnreachable = 10,  // couldn't connect, or the handshake didn't come
  kExitNetMismatch = 12,     // the other side's game, module, overlays or settings differ
  kExitNetDesync = 17,       // guest RAM differs
  kExitNetConnection = 18,   // the other side left or stopped answering during the game
};

} // namespace gp7
