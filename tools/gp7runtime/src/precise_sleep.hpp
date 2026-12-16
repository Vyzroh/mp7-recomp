// Sleeps for the pacing (fields, presents) that end close to the requested time.
//
// std::this_thread::sleep_until on Windows wakes on the system timer, 15.6 ms by
// default, so a field could end a whole field late: a paced w01 run had dips to
// 39-51 fields/s and 7 s of sound underrun while the same scene ran at 60-100
// unpaced. This waits on a high-resolution waitable timer (Windows 10 1803+) to
// about 0.5 ms before the time, then yields until it. Elsewhere, or without such
// a timer, it asks for 1 ms timer resolution and uses sleep_until.
#pragma once

#include <chrono>

namespace gp7 {

void PreciseSleepUntil(std::chrono::steady_clock::time_point due);

} // namespace gp7
