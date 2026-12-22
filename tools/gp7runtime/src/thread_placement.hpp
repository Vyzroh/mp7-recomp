// Keeps the guest thread and the GPU thread on separate physical cores.
//
// Measured on w01 (Vulkan, unthrottled, 8-core SMT CPU): left to the scheduler
// the two busy threads ran at 36-60 fields/s, and with one logical CPU per core
// at 60-67, because two hardware threads of one core share its execution units.
// Each thread gets a whole core (both of its logical CPUs); other threads are
// left alone. Windows only; elsewhere it does nothing.
#pragma once

namespace gp7 {

enum class ThreadRole { Guest, Gpu };

// Off until set: main.cpp turns it on with --window or --pin-threads (not for
// batches, whose many hosts would all pick the same two cores). Call before the
// threads start.
void SetThreadPlacement(bool on);
// Moves the calling thread to its role's core. False when placement is off, the
// CPU has fewer than two usable cores, or the system refused.
bool PlaceThisThread(ThreadRole role);

} // namespace gp7
