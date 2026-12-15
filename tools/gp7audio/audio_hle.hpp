// Native audio for Mario Party 7: AI DMA, ARAM DMA and the DSP's AX mixer,
// replaced at the console library's function level (docs/phase3/audio.md).
//
// Two modes, both opt-in through --native-io (not part of "all"):
// - "audio", Native: AIInitDMA, AIStartDMA, AIStopDMA, AIGetDMAStartAddr, ARStartDMA,
//   ARGetDMAStatus and the four DSP mailbox functions are host code; the mixer is
//   the native one and the sound goes out through SDL3 (or nowhere when the
//   emulator's audio backend is the null one).
// - "audio-shadow", Shadow: nothing is replaced. The native mixer runs next to the emulator's on
//   every command list and every byte it writes is compared with what the
//   emulator wrote. For tests.
//
// Environment variables (both modes):
//   GP7AUDIO_DUMP=<file>  writes every finished AI buffer (see tools/gp7audio/compare_audio.py)
//   GP7AUDIO_LOG=1        prints the first mismatches and other details to stderr
#pragma once

#include <vector>

#include "../mp7_host.hpp"

namespace gp7audio {

enum class Mode { Native, Shadow };

// Adds the handlers of `mode`. On the runner, audio_dolphin.cpp registers both
// parts with mp7::host::RegisterPart, so nothing needs to call this directly.
void AddAudio(std::vector<mp7::host::Function> *functions, Mode mode);

// One summary line per counter on stderr. Also printed at exit.
void PrintStats();

} // namespace gp7audio
