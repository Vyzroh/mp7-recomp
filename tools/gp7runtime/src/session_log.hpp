// Session reporting, startup environment header, scene change log, 60s progress summary,
// and background freeze watchdog.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace gp7::session {

// Returns the build version string ("dev" if empty or undefined).
std::string VersionString();

// Prints the startup [report] header lines (version/platform/arch, timestamp with UTC offset,
// OS name & build, launcher vs portable mode, free disk space of data_dir).
void PrintHeader(std::string_view version, const std::filesystem::path &data_dir);

// Counts compiled pack libraries in `pack_dir` matching `lib_ext`.
int CountCompiledPacks(const std::filesystem::path &pack_dir, std::string_view lib_ext);

// Shortens a stamp string for the [report] stamps line.
std::string ShortenStamp(std::string_view stamp);

// Prints the post-load [report] summary lines (region, compiled packs, compile mode, stamps).
void PrintLoadSummary(const char *region_name, const char *region_id, int revision,
                      int packs_ready, int packs_total, std::string_view compile_mode,
                      std::string_view module_stamp, std::string_view overlays_stamp);

struct VideoSnapshot {
  std::uint64_t swaps = 0;
  std::uint64_t presented = 0;
  std::uint64_t shaders = 0;
  bool active = false;
};

struct MonitorConfig {
  const std::atomic<bool> *game_running = nullptr;
  const std::uint8_t *ram = nullptr;
  std::size_t ram_size = 0;
  bool pal = false;
  std::function<VideoSnapshot()> video_snapshot;
  std::function<bool()> window_suppressed;  // true when minimized or paused/dragging
};

// Starts the background session/watchdog monitor thread.
void StartMonitor(MonitorConfig cfg);

// Stops the background thread and joins it.
void StopMonitor();

// Called on the guest thread once per VI field (lock-free, no heap allocations).
void OnField(std::uint64_t fields, std::uint64_t cycles, std::uint32_t pc, std::uint32_t lr);

// Optional notification when a .rel overlay is loaded/prefetched.
void OnRelActivity(const char *rel_name);

// Watchdog suppression helpers.
void SetWaitingForPack(const char *rel_name);
void ClearWaitingForPack();
void SetWaitingForNetplay(bool waiting);

// Test helper (--test-freeze): stalls the guest thread so the 10s watchdog fires.
void SetTestFreeze(bool enabled);

}  // namespace gp7::session
