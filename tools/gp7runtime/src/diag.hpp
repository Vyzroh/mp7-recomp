// Start-up diagnostics and power-throttling control, for finding out why a low-end PC or a
// laptop runs slowly. Windows only; elsewhere the functions only say so (or do nothing).
#pragma once

#include <string>

namespace gp7::diag {

// `--allow-power-throttling`: leave the process and its threads to Windows' EcoQoS.
void SetAllowPowerThrottling(bool allow);
bool PowerThrottlingAllowed();

// Prints `[diag]` lines: CPU, cores, affinity, RAM, AC/battery and battery saver, the active
// power scheme and Windows 11 power mode, the scheme's maximum processor state.
void PrintStartupDiagnostics();

// Opts the process out of EcoQoS and timer-resolution throttling
// (ProcessPowerThrottling, ControlMask set and StateMask 0) unless it is allowed. Prints
// the result.
void DisableProcessPowerThrottling();

// The same for the calling thread (ThreadPowerThrottling). Quiet except for the first
// thread of each name and for failures. Does nothing when throttling is allowed.
void DisableThreadPowerThrottling(const char *thread_name);

} // namespace gp7::diag
