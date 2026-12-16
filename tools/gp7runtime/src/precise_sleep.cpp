#include "precise_sleep.hpp"

#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#endif

namespace gp7 {

#ifdef _WIN32
namespace {

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

// One timer per thread that sleeps (the guest thread, the GPU thread). Null when
// the system has no high-resolution timers; then 1 ms timer resolution instead.
HANDLE ThreadTimer() {
  thread_local HANDLE timer = [] {
    HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           TIMER_ALL_ACCESS);
    if (!handle) {
      static const bool once = [] { return timeBeginPeriod(1) == TIMERR_NOERROR; }();
      (void)once;
    }
    return handle;
  }();
  return timer;
}

} // namespace

void PreciseSleepUntil(std::chrono::steady_clock::time_point due) {
  using namespace std::chrono;
  constexpr auto kSpin = microseconds(500);  // the timer's own error is about this
  HANDLE timer = ThreadTimer();
  for (;;) {
    const auto now = steady_clock::now();
    if (now >= due)
      return;
    const auto left = due - now;
    if (left <= kSpin) {
      std::this_thread::yield();
      continue;
    }
    if (!timer) {
      std::this_thread::sleep_until(due - kSpin);
      continue;
    }
    LARGE_INTEGER relative;  // negative: relative, in 100 ns units
    relative.QuadPart = -static_cast<LONGLONG>(duration_cast<nanoseconds>(left - kSpin).count() / 100);
    if (relative.QuadPart >= 0 || !SetWaitableTimerEx(timer, &relative, 0, nullptr, nullptr, nullptr, 0)) {
      std::this_thread::sleep_until(due - kSpin);
      continue;
    }
    WaitForSingleObject(timer, INFINITE);
  }
}
#else
void PreciseSleepUntil(std::chrono::steady_clock::time_point due) {
  std::this_thread::sleep_until(due);
}
#endif

} // namespace gp7
