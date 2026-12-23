#include "session_log.hpp"

#include "crash_report.hpp"
#include "gp7runtime/machine.hpp"
#include "host_log.hpp"
#include "mp7_region.hpp"
#include "save_paths.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__linux__)
#include <sys/utsname.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#endif

namespace gp7::session {
namespace {

using Clock = std::chrono::steady_clock;

const char *PlatformName() {
#if defined(_WIN32)
  return "Windows";
#elif defined(__APPLE__)
  return "macOS";
#elif defined(__linux__)
  return "Linux";
#else
  return "Unknown";
#endif
}

const char *ArchName() {
#if defined(_M_X86_64) || defined(__x86_64__) || defined(_M_X64)
  return "x64";
#elif defined(_M_ARM_64) || defined(__aarch64__) || defined(_M_ARM64)
  return "arm64";
#elif defined(_M_IX86) || defined(__i386__)
  return "x86";
#else
  return "unknown";
#endif
}

std::string TimestampWithOffset() {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  std::tm utc{};
#if defined(_WIN32)
  localtime_s(&local, &now);
  gmtime_s(&utc, &now);
#else
  localtime_r(&now, &local);
  gmtime_r(&now, &utc);
#endif
  char dt[32] = {};
  std::strftime(dt, sizeof(dt), "%Y-%m-%d %H:%M:%S", &local);

#if defined(_WIN32)
  const std::int64_t offset_sec = static_cast<std::int64_t>(_mkgmtime(&local)) -
                                  static_cast<std::int64_t>(now);
#else
  const std::int64_t offset_sec = static_cast<std::int64_t>(local.tm_gmtoff);
#endif
  const char sign = offset_sec >= 0 ? '+' : '-';
  const std::int64_t abs_sec = offset_sec >= 0 ? offset_sec : -offset_sec;
  const int hh = static_cast<int>(abs_sec / 3600);
  const int mm = static_cast<int>((abs_sec % 3600) / 60);
  char out[64] = {};
  std::snprintf(out, sizeof(out), "%s %c%02d:%02d", dt, sign, hh, mm);
  return out;
}

std::string OsDescription() {
#if defined(_WIN32)
  struct OsVerInfo {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
  };
  using RtlGetVersionFn = LONG(WINAPI *)(OsVerInfo *);
  if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
    const auto fn = reinterpret_cast<RtlGetVersionFn>(
        reinterpret_cast<void *>(GetProcAddress(ntdll, "RtlGetVersion")));
    if (fn) {
      OsVerInfo info{};
      info.dwOSVersionInfoSize = sizeof(info);
      if (fn(&info) == 0) {
        const char *name = "Windows";
        if (info.dwMajorVersion == 10 && info.dwBuildNumber >= 22000)
          name = "Windows 11";
        else if (info.dwMajorVersion == 10)
          name = "Windows 10";
        char buf[128] = {};
        std::snprintf(buf, sizeof(buf), "%s (%lu.%lu.%lu)", name, info.dwMajorVersion,
                      info.dwMinorVersion, info.dwBuildNumber);
        return buf;
      }
    }
  }
  return "Windows (unknown build)";
#elif defined(__linux__)
  std::string pretty = "Linux";
  std::ifstream os_release("/etc/os-release");
  for (std::string line; std::getline(os_release, line);) {
    if (line.rfind("PRETTY_NAME=", 0) == 0) {
      pretty = line.substr(12);
      if (pretty.size() >= 2 && pretty.front() == '"' && pretty.back() == '"')
        pretty = pretty.substr(1, pretty.size() - 2);
      break;
    }
  }
  std::string kernel = "unknown";
  struct utsname u {};
  if (uname(&u) == 0)
    kernel = u.release;
  const char *session = "unknown";
  if (const char *t = std::getenv("XDG_SESSION_TYPE"); t && *t) {
    std::string_view sv(t);
    if (sv == "wayland")
      session = "wayland";
    else if (sv == "x11")
      session = "x11";
    else if (sv == "tty")
      session = "tty";
    else
      session = "other";
  } else if (std::getenv("WAYLAND_DISPLAY")) {
    session = "wayland";
  } else if (std::getenv("DISPLAY")) {
    session = "x11";
  }
  return pretty + " (kernel " + kernel + ", session " + session + ")";
#elif defined(__APPLE__)
  char ver[64] = {};
  std::size_t size = sizeof(ver);
  if (sysctlbyname("kern.osproductversion", ver, &size, nullptr, 0) == 0 && ver[0])
    return std::string("macOS ") + ver;
  struct utsname u {};
  if (uname(&u) == 0)
    return std::string("macOS (Darwin ") + u.release + ")";
  return "macOS";
#else
  return "unknown";
#endif
}

std::uint64_t ProcessMemoryMB() {
#if defined(_WIN32)
  PROCESS_MEMORY_COUNTERS pmc{};
  pmc.cb = sizeof(pmc);
  using GetMemFn = BOOL(WINAPI *)(HANDLE, PPROCESS_MEMORY_COUNTERS, DWORD);
  static const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  static const auto fn = k32 ? reinterpret_cast<GetMemFn>(
                                   reinterpret_cast<void *>(GetProcAddress(k32, "K32GetProcessMemoryInfo")))
                             : nullptr;
  if (fn && fn(GetCurrentProcess(), &pmc, sizeof(pmc)))
    return static_cast<std::uint64_t>(pmc.WorkingSetSize / (1024u * 1024u));
  return 0;
#elif defined(__linux__)
  std::ifstream in("/proc/self/statm");
  unsigned long total = 0, resident = 0;
  if (in >> total >> resident) {
    const long page = sysconf(_SC_PAGESIZE);
    if (page > 0)
      return static_cast<std::uint64_t>(resident) * static_cast<std::uint64_t>(page) /
             (1024u * 1024u);
  }
  return 0;
#elif defined(__APPLE__)
  mach_task_basic_info info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                &count) == KERN_SUCCESS)
    return static_cast<std::uint64_t>(info.resident_size / (1024u * 1024u));
  return 0;
#else
  return 0;
#endif
}

std::string FormatUptime(double seconds) {
  const int total = std::max(0, static_cast<int>(seconds));
  char buf[32] = {};
  if (total < 3600)
    std::snprintf(buf, sizeof(buf), "%02d:%02d", total / 60, total % 60);
  else
    std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", total / 3600, (total % 3600) / 60, total % 60);
  return buf;
}

std::uint32_t ReadBe32(const std::uint8_t *ram, std::size_t ram_size, std::uint32_t addr) {
  addr &= 0x01FFFFFFu;
  if (!ram || addr + 4 > ram_size)
    return 0;
  const std::uint8_t *p = ram + addr;
  return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
         (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
}

std::string ReadSceneFromRam(const std::uint8_t *ram, std::size_t ram_size) {
  if (!ram || ram_size == 0)
    return {};
  const auto &addrs = mp7::ActiveRegion().start_at;
  if (addrs.current_overlay == 0 || addrs.overlay_table == 0)
    return {};
  const std::int32_t current = static_cast<std::int32_t>(ReadBe32(ram, ram_size, addrs.current_overlay));
  if (current < 0 || current >= 129)
    return {};
  const std::uint32_t name_ptr =
      ReadBe32(ram, ram_size, addrs.overlay_table + static_cast<std::uint32_t>(current) * 8u);
  if (name_ptr < 0x80000000u || name_ptr >= 0x81800000u)
    return {};
  const std::uint32_t off = name_ptr & 0x01FFFFFFu;
  if (off >= ram_size)
    return {};
  const std::size_t max_len = std::min<std::size_t>(32, ram_size - off);
  const char *raw = reinterpret_cast<const char *>(ram + off);
  std::string path(raw, strnlen(raw, max_len));
  std::transform(path.begin(), path.end(), path.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (const auto slash = path.find('/'); slash != std::string::npos)
    path.erase(0, slash + 1);
  if (const auto dot = path.find('.'); dot != std::string::npos)
    path.resize(dot);
  return path;
}

std::string CleanRelStem(const char *rel_name) {
  if (!rel_name || !*rel_name)
    return {};
  std::string s(rel_name);
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (const auto slash = s.find_last_of("/\\"); slash != std::string::npos)
    s.erase(0, slash + 1);
  if (const auto dot = s.find('.'); dot != std::string::npos)
    s.resize(dot);
  return s;
}

struct MonitorState {
  MonitorConfig cfg;
  Clock::time_point start_time = Clock::now();
  std::atomic<bool> stop{false};
  std::atomic<bool> running{false};
  std::mutex cv_mutex;
  std::condition_variable cv;
  std::thread thread;

  // Updated from guest thread in OnField.
  std::atomic<std::uint64_t> fields{0};
  std::atomic<std::uint64_t> cycles{0};
  std::atomic<std::uint32_t> pc{0};
  std::atomic<std::uint32_t> lr{0};

  // Frame timing accumulators for the 60s [session] line.
  std::atomic<std::uint64_t> win_fields{0};
  std::atomic<std::uint64_t> win_over_25{0};
  std::atomic<std::uint64_t> win_over_50{0};
  std::atomic<std::uint64_t> win_max_us{0};
  std::atomic<std::uint64_t> win_cycles_start{0};
  Clock::time_point last_field_tp{};
  bool have_last_field_tp = false;

  // Scene tracking.
  std::mutex scene_mutex;
  std::string scene = "none";
  std::string waiting_rel;
  bool waiting_pack = false;

  // Watchdog state.
  std::atomic<bool> waiting_netplay{false};
  std::atomic<bool> test_freeze{false};
  std::atomic<bool> test_freeze_done{false};
};

MonitorState &State() {
  static MonitorState *s = new MonitorState;
  return *s;
}

void UpdateScene(const std::string &next) {
  if (next.empty())
    return;
  MonitorState &s = State();
  double uptime = 0.0;
  bool changed = false;
  {
    const std::lock_guard lock(s.scene_mutex);
    if (s.scene != next) {
      s.scene = next;
      changed = true;
      uptime = std::chrono::duration<double>(Clock::now() - s.start_time).count();
    }
  }
  if (changed) {
    crash::SetScene(next);
    std::printf("[session] %s scene=%s\n", FormatUptime(uptime).c_str(), next.c_str());
    std::fflush(stdout);
  }
}

std::string CurrentScene() {
  MonitorState &s = State();
  const std::lock_guard lock(s.scene_mutex);
  return s.scene;
}

void MonitorLoop() {
  crash::SetThreadRole("watchdog");
  MonitorState &s = State();
  const Clock::time_point start = s.start_time;
  Clock::time_point last_progress = Clock::now();
  Clock::time_point last_summary = Clock::now();
  Clock::time_point last_pack_note{};
  std::uint64_t last_fields = s.fields.load(std::memory_order_relaxed);
  std::uint64_t summary_cycles_prev = s.cycles.load(std::memory_order_relaxed);
  std::uint64_t prev_swaps = 0;
  std::uint64_t prev_presented = 0;
  bool reported_10 = false;
  bool reported_60 = false;
  bool reported_pack = false;
  bool reported_pack_60 = false;
  bool reported_netplay = false;
  bool reported_netplay_60 = false;

  for (;;) {
    {
      std::unique_lock lock(s.cv_mutex);
      s.cv.wait_for(lock, std::chrono::milliseconds(250),
                    [&] { return s.stop.load(std::memory_order_acquire); });
      if (s.stop.load(std::memory_order_acquire))
        break;
    }

    const auto now = Clock::now();
    const bool game_on =
        !s.cfg.game_running || s.cfg.game_running->load(std::memory_order_acquire);
    if (!game_on) {
      last_progress = now;
      last_summary = now;
      continue;
    }

    const bool suppressed =
        s.cfg.window_suppressed && s.cfg.window_suppressed();
    const bool netplay_wait = s.waiting_netplay.load(std::memory_order_relaxed);

    std::string pack_rel;
    bool pack_wait = false;
    {
      const std::lock_guard lock(s.scene_mutex);
      pack_wait = s.waiting_pack;
      pack_rel = s.waiting_rel;
    }

    const std::uint64_t cur_fields = s.fields.load(std::memory_order_relaxed);
    if (cur_fields != last_fields) {
      if (reported_10 || reported_60) {
        const double stalled_s = std::chrono::duration<double>(now - last_progress).count();
        std::fprintf(stderr, "[watchdog] recovered after %.1f s (scene=%s)\n", stalled_s,
                     CurrentScene().c_str());
        std::fflush(stderr);
      }
      last_fields = cur_fields;
      last_progress = now;
      reported_10 = false;
      reported_60 = false;
      reported_pack = false;
      reported_pack_60 = false;
      reported_netplay = false;
      reported_netplay_60 = false;
    } else if (netplay_wait) {
      const double wait_s = std::chrono::duration<double>(now - last_progress).count();
      if (wait_s >= 10.0 && (!reported_netplay || (!reported_netplay_60 && wait_s >= 60.0))) {
        if (!reported_netplay)
          reported_netplay = true;
        else
          reported_netplay_60 = true;
        std::fprintf(stderr, "[watchdog] waiting for the other players (%.0f s)\n", wait_s);
        std::fflush(stderr);
      }
    } else if (pack_wait) {
      const double wait_s = std::chrono::duration<double>(now - last_progress).count();
      if (!reported_pack || (!reported_pack_60 && wait_s >= 60.0)) {
        if (!reported_pack)
          reported_pack = true;
        else
          reported_pack_60 = true;
        last_pack_note = now;
        std::fprintf(stderr, "[watchdog] waiting for pack to compile: %s (%.0f s)\n",
                     pack_rel.empty() ? "unknown" : pack_rel.c_str(), wait_s);
        std::fflush(stderr);
      }
    } else if (suppressed) {
      last_progress = now;
      reported_10 = false;
      reported_60 = false;
    } else {
      const double stalled_s = std::chrono::duration<double>(now - last_progress).count();
      const bool emit = (stalled_s >= 10.0 && !reported_10) || (stalled_s >= 60.0 && !reported_60);
      if (emit) {
        if (stalled_s >= 60.0)
          reported_60 = true;
        reported_10 = true;

        std::string gpu_desc = "none";
        if (s.cfg.video_snapshot) {
          const VideoSnapshot vs = s.cfg.video_snapshot();
          if (vs.active) {
            if (vs.swaps != prev_swaps || vs.presented != prev_presented) {
              gpu_desc = "active (swaps=" + std::to_string(vs.swaps) +
                         " presented=" + std::to_string(vs.presented) +
                         " shaders=" + std::to_string(vs.shaders) + ")";
            } else {
              gpu_desc = "idle/waiting (swaps=" + std::to_string(vs.swaps) +
                         " presented=" + std::to_string(vs.presented) +
                         " shaders=" + std::to_string(vs.shaders) + ")";
            }
            prev_swaps = vs.swaps;
            prev_presented = vs.presented;
          }
        }
        std::fprintf(stderr,
                     "[watchdog] stalled for %.0f s: pc 0x%08X lr 0x%08X scene=%s gpu=%s\n",
                     stalled_s, s.pc.load(std::memory_order_relaxed),
                     s.lr.load(std::memory_order_relaxed), CurrentScene().c_str(),
                     gpu_desc.c_str());
        std::fflush(stderr);
      }
    }

    // 60 s periodic session summary.
    const double win_s = std::chrono::duration<double>(now - last_summary).count();
    if (win_s >= 60.0) {
      const std::uint64_t wf = s.win_fields.exchange(0, std::memory_order_relaxed);
      const std::uint64_t o25 = s.win_over_25.exchange(0, std::memory_order_relaxed);
      const std::uint64_t o50 = s.win_over_50.exchange(0, std::memory_order_relaxed);
      const std::uint64_t max_us = s.win_max_us.exchange(0, std::memory_order_relaxed);
      const std::uint64_t cur_cycles = s.cycles.load(std::memory_order_relaxed);
      const std::uint64_t dc = cur_cycles >= summary_cycles_prev ? cur_cycles - summary_cycles_prev : 0;
      summary_cycles_prev = cur_cycles;
      last_summary = now;

      const double avg_fps = win_s > 0.0 ? static_cast<double>(wf) / win_s : 0.0;
      const double low_fps = max_us > 0 ? 1'000'000.0 / static_cast<double>(max_us) : avg_fps;
      const double guest_s = static_cast<double>(dc) / Machine::kCyclesPerSecond;
      const double speed_pct = win_s > 0.0 ? (guest_s / win_s) * 100.0 : 0.0;
      std::uint64_t shaders = 0;
      if (s.cfg.video_snapshot) {
        const VideoSnapshot vs = s.cfg.video_snapshot();
        shaders = vs.shaders;
      }
      const std::uint64_t mem_mb = ProcessMemoryMB();
      const double uptime = std::chrono::duration<double>(now - start).count();

      std::printf("[session] %s fps=%.1f (low %.1f) speed=%.0f%% >25ms=%llu >50ms=%llu "
                  "shaders=%llu mem=%lluMB scene=%s\n",
                  FormatUptime(uptime).c_str(), avg_fps, low_fps, speed_pct,
                  static_cast<unsigned long long>(o25), static_cast<unsigned long long>(o50),
                  static_cast<unsigned long long>(shaders),
                  static_cast<unsigned long long>(mem_mb), CurrentScene().c_str());
      std::fflush(stdout);
    }
  }
}

}  // namespace

std::string VersionString() {
#ifdef MP7_RECOMP_VERSION
  constexpr std::string_view v = MP7_RECOMP_VERSION;
  if (!v.empty())
    return std::string(v);
#endif
  return "dev";
}

void PrintHeader(std::string_view version, const std::filesystem::path &data_dir) {
  const std::string ver = version.empty() ? VersionString() : std::string(version);
  std::printf("[report] Mario Party 7 Recompiled %s (%s, %s)\n", ver.c_str(), PlatformName(),
              ArchName());
  std::printf("[report] started: %s\n", TimestampWithOffset().c_str());
  std::printf("[report] os: %s\n", OsDescription().c_str());
  const char *rl = std::getenv("RECOMPLAUNCHER");
  std::printf("[report] mode: %s\n", (rl && *rl) ? "RecompLauncher" : "portable");

  try {
    std::error_code ec;
    const std::filesystem::path space_target =
        data_dir.empty() ? std::filesystem::current_path(ec) : data_dir;
    const auto sp = std::filesystem::space(space_target, ec);
    if (!ec) {
      const double free_gib = static_cast<double>(sp.available) / (1024.0 * 1024.0 * 1024.0);
      std::printf("[report] free disk space: %.1f GiB (%s)\n", free_gib,
                  HostLog::RedactHome(PathToUtf8(space_target)).c_str());
    } else {
      std::printf("[report] free disk space: unknown\n");
    }
  } catch (...) {
    std::printf("[report] free disk space: unknown\n");
  }
  std::fflush(stdout);
}

int CountCompiledPacks(const std::filesystem::path &pack_dir, std::string_view lib_ext) {
  if (pack_dir.empty())
    return 0;
  try {
    std::error_code ec;
    if (!std::filesystem::is_directory(pack_dir, ec))
      return 0;
    int count = 0;
    for (const auto &entry : std::filesystem::directory_iterator(pack_dir, ec)) {
      if (!entry.is_regular_file(ec))
        continue;
      if (PathToUtf8(entry.path().extension()) == lib_ext)
        ++count;
    }
    return count;
  } catch (...) {
    return 0;
  }
}

std::string ShortenStamp(std::string_view stamp) {
  if (stamp.empty())
    return "none";
  if (stamp == "none")
    return "none";
  // Keep "unstamped" prefix short if present.
  std::string s(stamp);
  if (s.rfind("unstamped ", 0) == 0) {
    if (const auto h = s.find("hash="); h != std::string::npos) {
      std::string hash = s.substr(h + 5);
      if (hash.size() > 12)
        hash.resize(12);
      return "unstamped-" + hash;
    }
  }
  if (s.size() > 24) {
    return s.substr(0, 12) + "..." + s.substr(s.size() - 8);
  }
  return s;
}

void PrintLoadSummary(const char *region_name, const char *region_id, int revision,
                      int packs_ready, int packs_total, std::string_view compile_mode,
                      std::string_view module_stamp, std::string_view overlays_stamp) {
  std::printf("[report] region: %s (%s Rev %d)\n", region_name ? region_name : "unknown",
              region_id ? region_id : "?", revision);
  if (packs_total > 0)
    std::printf("[report] packs: %d/%d compiled\n", packs_ready, packs_total);
  else
    std::printf("[report] packs: %d compiled\n", packs_ready);
  std::printf("[report] compile mode: %.*s\n", static_cast<int>(compile_mode.size()),
              compile_mode.data());
  std::printf("[report] stamps: module=%s overlays=%s\n", ShortenStamp(module_stamp).c_str(),
              ShortenStamp(overlays_stamp).c_str());
  std::fflush(stdout);
}

void StartMonitor(MonitorConfig cfg) {
  MonitorState &s = State();
  if (s.running.exchange(true))
    return;
  s.cfg = std::move(cfg);
  s.start_time = Clock::now();
  s.stop.store(false, std::memory_order_release);
  s.fields.store(0, std::memory_order_relaxed);
  s.cycles.store(0, std::memory_order_relaxed);
  s.win_fields.store(0, std::memory_order_relaxed);
  s.win_over_25.store(0, std::memory_order_relaxed);
  s.win_over_50.store(0, std::memory_order_relaxed);
  s.win_max_us.store(0, std::memory_order_relaxed);
  s.have_last_field_tp = false;
  s.thread = std::thread(MonitorLoop);
}

void StopMonitor() {
  MonitorState &s = State();
  if (!s.running.exchange(false))
    return;
  {
    const std::lock_guard lock(s.cv_mutex);
    s.stop.store(true, std::memory_order_release);
  }
  s.cv.notify_all();
  if (s.thread.joinable())
    s.thread.join();
}

void OnField(std::uint64_t fields, std::uint64_t cycles, std::uint32_t pc, std::uint32_t lr) {
  MonitorState &s = State();
  // --test-freeze: stall the guest thread once for 12 seconds so the watchdog triggers
  // and then recovers cleanly.
  if (s.test_freeze.load(std::memory_order_relaxed) && fields >= 30 &&
      !s.test_freeze_done.exchange(true, std::memory_order_relaxed)) {
    std::fprintf(stderr, "[test] simulating guest freeze for 12 s\n");
    std::fflush(stderr);
    std::this_thread::sleep_for(std::chrono::seconds(12));
  }

  s.fields.store(fields, std::memory_order_relaxed);
  s.cycles.store(cycles, std::memory_order_relaxed);
  s.pc.store(pc, std::memory_order_relaxed);
  s.lr.store(lr, std::memory_order_relaxed);
  crash::SetGuestTime(cycles, fields);

  const auto now = Clock::now();
  if (s.have_last_field_tp) {
    const std::uint64_t dt_us = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now - s.last_field_tp).count());
    if (dt_us > 25000)
      s.win_over_25.fetch_add(1, std::memory_order_relaxed);
    if (dt_us > 50000)
      s.win_over_50.fetch_add(1, std::memory_order_relaxed);
    std::uint64_t cur_max = s.win_max_us.load(std::memory_order_relaxed);
    while (dt_us > cur_max &&
           !s.win_max_us.compare_exchange_weak(cur_max, dt_us, std::memory_order_relaxed)) {}
  }
  s.last_field_tp = now;
  s.have_last_field_tp = true;
  s.win_fields.fetch_add(1, std::memory_order_relaxed);

  // Sample active overlay from RAM periodically (every 15 fields = ~4x/sec).
  if ((fields % 15) == 1 && s.cfg.ram && s.cfg.ram_size > 0) {
    const std::string ram_scene = ReadSceneFromRam(s.cfg.ram, s.cfg.ram_size);
    if (!ram_scene.empty())
      UpdateScene(ram_scene);
  }
}

void OnRelActivity(const char *rel_name) {
  const std::string stem = CleanRelStem(rel_name);
  if (!stem.empty())
    UpdateScene(stem);
}

void SetWaitingForPack(const char *rel_name) {
  MonitorState &s = State();
  const std::lock_guard lock(s.scene_mutex);
  s.waiting_pack = true;
  s.waiting_rel = rel_name ? rel_name : "";
}

void ClearWaitingForPack() {
  MonitorState &s = State();
  const std::lock_guard lock(s.scene_mutex);
  s.waiting_pack = false;
  s.waiting_rel.clear();
}

void SetWaitingForNetplay(bool waiting) {
  State().waiting_netplay.store(waiting, std::memory_order_relaxed);
}

void SetTestFreeze(bool enabled) {
  MonitorState &s = State();
  s.test_freeze.store(enabled, std::memory_order_relaxed);
  if (enabled)
    s.test_freeze_done.store(false, std::memory_order_relaxed);
}

}  // namespace gp7::session
