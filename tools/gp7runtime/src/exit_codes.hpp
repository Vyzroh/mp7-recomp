#pragma once

// Every exit code MP7NativeHost returns. 1-5 and 10-18 are the numbers the launcher
// explains in recomplauncher.json "exit_codes" (tests/test_native_host_startup.py checks
// this table against it); kAlert has no launcher message.
namespace gp7 {

enum ExitCode : int {
  kExitOk = 0,
  kExitCouldNotStart = 1,    // usage error, bad flag/config value, window/video/other failure
  kExitBadGame = 2,          // game files missing or failing validation
  kExitNativeCodeMissing = 3,  // the native module or overlay library doesn't load or fit
  kExitNativeMiss = 4,       // run time: the guest reached code that isn't recompiled
  kExitStartAtNotReached = 5,  // closed before --start-at's target
  kExitAlert = 9,            // an [alert] was raised during an otherwise clean run (no launcher message)
  kExitNetUnreachable = 10,  // couldn't connect, or the handshake didn't come
  kExitNetMismatch = 12,     // the other side's game, module, overlays or settings differ
  kExitNetDesync = 17,       // guest RAM differs
  kExitNetConnection = 18,   // the other side left or stopped answering during the game
};

} // namespace gp7
