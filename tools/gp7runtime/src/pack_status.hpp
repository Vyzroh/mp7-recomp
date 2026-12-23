// Queries MP7RecompPrepare --pack-status and formats human-readable time estimates.
#pragma once

#include <filesystem>
#include <string>

namespace gp7 {

struct PackStatus {
  bool valid = false;
  int ready = 0;
  int total = 0;
  int missing_boards = 0;
  int missing_minigames = 0;
  int eta_full = -1;
  int eta_background = -1;
  int eta_median_minigame = -1;
  int eta_largest_minigame = -1;

  bool AllReady() const { return valid && total > 0 && ready >= total; }
  bool HasMissing() const { return valid && total > 0 && ready < total; }
};

// Returns MP7_PREPARE_EXE (test override, documented for tests) if set and existing,
// otherwise <exe_dir>/MP7RecompPrepare[.exe] if it exists, else empty.
std::filesystem::path ResolvePrepareExe(const std::filesystem::path &exe_dir);

// Parses stdout lines from `MP7RecompPrepare --pack-status`.
PackStatus ParsePackStatusOutput(const std::string &output);

// Runs `<prepare_exe> --data <data_dir> --pack-status [--jobs <max_jobs>]` with a hidden
// window and parses its stdout. Returns valid=false if the program is missing or fails.
PackStatus QueryPackStatus(const std::filesystem::path &prepare_exe,
                           const std::filesystem::path &data_dir, int max_jobs = 0);

// Rounds a duration in seconds to a friendly estimate ("about 10 seconds", "about 12 minutes",
// "about 1 hour 30 minutes"), or "not measured yet" when seconds < 0.
std::string FormatApproxTime(int seconds);

}  // namespace gp7
