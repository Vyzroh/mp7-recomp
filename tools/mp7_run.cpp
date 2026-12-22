// Mario Party 7 (GP7E01) Native Runner with:
// - 4-Port Local Multiplayer (2-4P / 8-Player Mode)
// - GameCube Online Netplay (m_pad_map + --netplay-menu)
// - GameCube Microphone in Slot B (Windows/system default mic via Cubeb)
// - Recomp Achievements (RAM reader + 60 Hz frame loop; no-op outside RecompLauncher)

#include "cache_affinity.hpp"
#include "dol_patch.hpp"
#include "frontend_config.hpp"
#include "mp7_hle_options.hpp"
#include "mp7_replay.hpp"
#include "mp7_start_at.hpp"
#include "moderngekko/game.hpp"
#include "moderngekko/runtime.hpp"
#include "netplay_compatibility.hpp"
#include "netplay_session.hpp"

#include <rl_achievements.h>

#include "Common/HookableEvent.h"
#include "Common/StringUtil.h"
#include "Core/Core.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/StaticRecomp/StaticRecompCoverage.h"
#include "Core/PowerPC/StaticRecomp/StaticRecompOverlays.h"
#include "Core/System.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace moderngekko::frontend {
int RunNetplayMenu(RuntimeConfig runtime_config, ConfigResult frontend_config);
} // namespace moderngekko::frontend

namespace fs = std::filesystem;

namespace {
#ifndef MODERNGEKKO_RUNNER_NAME
#define MODERNGEKKO_RUNNER_NAME "MP7RecompRunner"
#endif

#ifndef MODERNGEKKO_USER_DIRECTORY_NAME
#define MODERNGEKKO_USER_DIRECTORY_NAME "MP7Recomp"
#endif

constexpr const char *kKeyboardDevice = "DInput/0/Keyboard Mouse";
// Exit codes that recomplauncher.json explains to the player.
constexpr int kNativeCodeMissing = 3; // with --no-fallback: setup has to run again
constexpr int kNativeCodeMissed = 4;  // with --no-fallback: the game needed other code
constexpr int kNotReached = 5;        // --start-at or --replay didn't get to its end

volatile std::sig_atomic_t s_stop_requested = 0;
std::atomic<bool> s_fallback_used{false};  // only set with --no-fallback

void HandleStopSignal(int) { s_stop_requested = 1; }

#if defined(_WIN32)
bool OsPipe(int fds[2]) { return _pipe(fds, 1 << 16, _O_BINARY | _O_NOINHERIT) == 0; }
int OsDup(int fd) { return _dup(fd); }
bool OsDup2(int from, int to) { return _dup2(from, to) == 0; }
void OsClose(int fd) { _close(fd); }
long OsRead(int fd, char *buffer, unsigned size) { return _read(fd, buffer, size); }
long OsWrite(int fd, const char *buffer, unsigned size) { return _write(fd, buffer, size); }
#else
bool OsPipe(int fds[2]) {
  if (pipe(fds) != 0)
    return false;
  fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  return true;
}
int OsDup(int fd) { return dup(fd); }
bool OsDup2(int from, int to) { return dup2(from, to) == to; }
void OsClose(int fd) { close(fd); }
long OsRead(int fd, char *buffer, unsigned size) {
  long count;
  do
    count = static_cast<long>(read(fd, buffer, size));
  while (count < 0 && errno == EINTR);
  return count;
}
long OsWrite(int fd, const char *buffer, unsigned size) {
  return static_cast<long>(write(fd, buffer, size));
}
#endif

std::string LocalTime(const char *format) {
  const std::time_t now = std::time(nullptr);
  std::tm parts{};
#if defined(_WIN32)
  localtime_s(&parts, &now);
#else
  localtime_r(&now, &parts);
#endif
  char text[64];
  return std::strftime(text, sizeof(text), format, &parts) ? text : "";
}

// Copies everything the process writes to stdout and stderr, the core's own
// lines included, into {user}/Logs/runner.log. The text still reaches the
// original streams. What comes before the user folder is known is kept until
// Open(). With exit code 4, Finish() also writes Logs/native-miss-<time>.txt.
class RunnerLog {
public:
  // Never destroyed: the copying threads may still run when the process exits.
  static RunnerLog &Get() {
    static RunnerLog *log = new RunnerLog;
    return *log;
  }

  void Start() {
    std::fflush(stdout);
    std::fflush(stderr);
    Redirect(m_streams[0], stdout, 1);
    Redirect(m_streams[1], stderr, 2);
    // A pipe would make stdout fully buffered, and scripts read the output live.
#if defined(_WIN32)
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
    std::setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);
#endif
    // Also for std::exit(), so that its last message isn't lost in the pipe.
    std::atexit([] { Get().Finish(std::nullopt); });
  }

  void Open(const fs::path &logs, std::string_view command_line) {
    std::error_code ec;
    fs::create_directories(logs, ec);
    const std::lock_guard lock(m_mutex);
    if (m_file)
      return;
    // A second game with the same user folder (a netplay test on one PC) gets
    // its own file instead of overwriting the first one's.
    m_log_name = "runner.log";
    m_file = OpenUnshared(logs / m_log_name);
    if (!m_file) {
      m_log_name = "runner-" + std::to_string(ProcessId()) + ".log";
      m_file = OpenUnshared(logs / m_log_name);
    }
    if (!m_file)
      return;
    m_logs = logs;
    const std::string header = MODERNGEKKO_RUNNER_NAME " log, " +
                               LocalTime("%Y-%m-%d %H:%M:%S") + "\ncommand line:" +
                               std::string(command_line) + "\n\n";
    Write(header);
    Write(m_pending);
    m_pending.clear();
  }

  void Finish(std::optional<int> exit_code) {
    if (m_finished.exchange(true))
      return;
    std::cout.flush();
    std::cerr.flush();
    std::fflush(stdout);
    std::fflush(stderr);
    for (Stream &stream : m_streams) {
      if (!stream.redirected)
        continue;
      // Closing the last write end of the pipe ends its copying thread.
      if (stream.original >= 0) {
        OsDup2(stream.original, stream.fd);
        OsClose(stream.original);
      } else {
        OsClose(stream.fd);
      }
      if (stream.done.wait_for(std::chrono::seconds(2)) == std::future_status::ready)
        stream.pump.join();
      else
        stream.pump.detach();  // a child process still holds the pipe
    }
    const std::lock_guard lock(m_mutex);
    for (Stream &stream : m_streams) {
      if (!stream.partial.empty())
        AddLine(stream.partial);
      stream.partial.clear();
    }
    if (!m_file)
      return;
    if (exit_code)
      Write("\nrunner: exit code " + std::to_string(*exit_code) + "\n");
    std::fclose(m_file);
    m_file = nullptr;
    if (exit_code == kNativeCodeMissed)
      WriteMissReport();
  }

private:
  struct Stream {
    int fd = -1;
    int original = -1;
    bool redirected = false;
    std::thread pump;
    std::future<void> done;
    std::string partial;
  };

  static constexpr std::string_view kMissMarker = "[staticrecomp] not native:";
  static constexpr std::size_t kTailLines = 80;
  static constexpr std::size_t kPendingLimit = 4u << 20;

  void Redirect(Stream &stream, std::FILE *file, int fd) {
#if defined(_WIN32)
    if (_fileno(file) != fd)
      return;  // no such stream, for example without a console
#else
    if (fileno(file) != fd)
      return;
#endif
    int fds[2];
    if (!OsPipe(fds))
      return;
    stream.fd = fd;
    stream.original = OsDup(fd);
    if (!OsDup2(fds[1], fd)) {
      OsClose(fds[0]);
      OsClose(fds[1]);
      if (stream.original >= 0)
        OsClose(stream.original);
      stream.original = -1;
      return;
    }
    OsClose(fds[1]);
    stream.redirected = true;
    std::promise<void> done;
    stream.done = done.get_future();
    // The thread writes to its own duplicate: Finish() closes stream.original
    // while the thread may still be copying its last chunk, and a write to a
    // closed descriptor makes the CRT fail fast (0xC0000409).
    const int sink = stream.original >= 0 ? OsDup(stream.original) : -1;
    stream.pump = std::thread([this, &stream, sink, read_fd = fds[0], done = std::move(done)]() mutable {
      char buffer[4096];
      for (;;) {
        const long count = OsRead(read_fd, buffer, sizeof(buffer));
        if (count <= 0)
          break;
        for (long written = 0; sink >= 0 && written < count;) {
          const long part = OsWrite(sink, buffer + written,
                                    static_cast<unsigned>(count - written));
          if (part <= 0)
            break;
          written += part;
        }
        Record(stream, std::string_view(buffer, static_cast<std::size_t>(count)));
      }
      OsClose(read_fd);
      if (sink >= 0)
        OsClose(sink);
      done.set_value();
    });
  }

  void Write(std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), m_file);
    std::fflush(m_file);
  }

  static unsigned long ProcessId() {
#if defined(_WIN32)
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(getpid());
#endif
  }

  // Opens for writing only if no other process is writing to it.
  static std::FILE *OpenUnshared(const fs::path &path) {
#if defined(_WIN32)
    int fd = -1;
    if (_wsopen_s(&fd, path.c_str(), _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY | _O_NOINHERIT,
                  _SH_DENYWR, _S_IREAD | _S_IWRITE) != 0)
      return nullptr;
    std::FILE *file = _fdopen(fd, "wb");
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
      return nullptr;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0 || ftruncate(fd, 0) != 0) {
      close(fd);
      return nullptr;
    }
    std::FILE *file = fdopen(fd, "wb");
#endif
    if (!file)
      OsClose(fd);
    return file;
  }

  void Record(Stream &stream, std::string_view text) {
    const std::lock_guard lock(m_mutex);
    if (m_file) {
      Write(text);
    } else if (m_pending.size() < kPendingLimit) {
      m_pending.append(text);
    }
    stream.partial.append(text);
    for (std::size_t end; (end = stream.partial.find('\n')) != std::string::npos;) {
      std::string line = stream.partial.substr(0, end);
      stream.partial.erase(0, end + 1);
      AddLine(std::move(line));
    }
  }

  void AddLine(std::string line) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.find(kMissMarker) != std::string::npos && m_misses.size() < 20)
      m_misses.push_back(line);
    m_tail.push_back(std::move(line));
    if (m_tail.size() > kTailLines)
      m_tail.pop_front();
  }

  void WriteMissReport() {
    const std::string stem = "native-miss-" + LocalTime("%Y-%m-%d_%H%M%S");
    fs::path path = m_logs / (stem + ".txt");
    if (std::error_code ec; fs::exists(path, ec))
      path = m_logs / (stem + "-" + std::to_string(ProcessId()) + ".txt");
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
      return;
    out << "The game reached code that isn't recompiled, so it was stopped (exit code 4).\n"
           "Please report this file. The whole output is in "
        << m_log_name << ".\n\n";
    if (m_misses.empty())
      out << "No address was printed.\n";
    for (const std::string &line : m_misses)
      out << line << '\n';
    out << "\nLast lines of the output:\n";
    for (const std::string &line : m_tail)
      out << line << '\n';
  }

  Stream m_streams[2];
  std::atomic<bool> m_finished{false};
  std::mutex m_mutex;
  std::FILE *m_file = nullptr;
  std::string m_log_name;
  fs::path m_logs;
  std::string m_pending;
  std::vector<std::string> m_misses;
  std::deque<std::string> m_tail;
};

// Recomp Achievements memory callback: safely reads GameCube MEM1 (24 MB)
// while the core is running; returns 0 when stopped or out of bounds.
std::uint32_t ReadGameCubeRam(std::uint32_t address, std::uint8_t *buffer,
                              std::uint32_t num_bytes, void *) {
  if (!buffer || num_bytes == 0)
    return 0;
  auto &system = Core::System::GetInstance();
  if (Core::GetState(system) != Core::State::Running)
    return 0;
  auto &memory = system.GetMemory();
  const std::uint8_t *ram = memory.GetRAM();
  const std::uint32_t ram_size = memory.GetRamSize();
  if (!ram || ram_size == 0)
    return 0;
  const std::uint32_t phys = address & 0x1FFFFFFFu;
  if (phys >= ram_size || num_bytes > ram_size - phys)
    return 0;
  std::memcpy(buffer, ram + phys, num_bytes);
  return num_bytes;
}

void Usage() {
  std::cerr << "usage: " MODERNGEKKO_RUNNER_NAME
               " [--game <extracted-root>] [--module <path>]\n"
               "       [--user-dir <path>] [--title <text>] [--load-state <path>]\n"
               "       [--graphics <backend>] [--audio <backend>] [--mute]\n"
               "       [--mic | --no-mic] [--mods <directory>] [--no-mods]\n"
               "       [--wayland] [-X11] [--headless] [--allow-interpreter]\n"
               "       [--auto-controllers] [--cache-affinity | --no-cache-affinity]\n"
               "       [--netplay-menu | --netplay-host | --netplay-join <host>] [--netplay-port <port>]\n"
               "       [--nickname <name>] [--buffer <auto|1-20>] [--controller <device>]...\n"
               "       [--reset-graphics]  restore default graphics settings in config.ini\n"
               "       [--coverage-report <path>]  diagnostic: log code that didn't run natively\n"
               "                                   (relative paths go to the user Logs folder)\n"
               "       [--native-overlays <path>]  use a library of recompiled overlays\n"
               "       [--no-fallback]  stop with exit code 4 if code doesn't run natively\n"
               "       [--native-io <parts>]  replace console hardware with native code; parts:\n"
               "                              restart,disc,card,pad,mic,time or all\n"
               "       [--replay <script> --replay-out <folder>]  diagnostic: repeatable input run\n"
               "       [--start-at <overlay>]  start at a minigame (m701), board (w01) or the\n"
               "                               developers' overlay menu (menu)\n"
               "       [--start-players <0-8>]  how many players are people there, default 1\n"
               "       With no --game, boots the path in default-game.txt.\n";
}

fs::path ReadDefaultGame(const fs::path &user_directory,
                         const fs::path &executable_directory) {
#ifdef MODERNGEKKO_PORTABLE_DEFAULT_GAME
  const fs::path default_file = executable_directory / "default-game.txt";
#else
  const fs::path default_file = user_directory / "default-game.txt";
#endif
  std::ifstream file(default_file);
  std::string path;
  std::getline(file, path);
  if (!path.empty() && path.back() == '\r')
    path.pop_back();
  fs::path result(path);
  if (result.is_relative())
    result = executable_directory / result;
  return result;
}

fs::path DefaultUserDirectory() {
#if defined(_WIN32)
  if (const char *local_app_data = std::getenv("LOCALAPPDATA"))
    return fs::path(local_app_data) / MODERNGEKKO_USER_DIRECTORY_NAME;
#endif
  if (const char *xdg = std::getenv("XDG_DATA_HOME"))
    return fs::path(xdg) / MODERNGEKKO_USER_DIRECTORY_NAME;
  if (const char *home = std::getenv("HOME"))
    return fs::path(home) / ".local" / "share" / MODERNGEKKO_USER_DIRECTORY_NAME;
  return std::string(MODERNGEKKO_USER_DIRECTORY_NAME) + "-user";
}

std::string LibrarySuffix() {
#if defined(_WIN32)
  return ".dll";
#elif defined(__APPLE__)
  return ".dylib";
#else
  return ".so";
#endif
}

fs::path ExecutableDirectory(const char *argv0) {
  std::error_code ec;
#if defined(__linux__)
  const fs::path proc_exe = fs::read_symlink("/proc/self/exe", ec);
  if (!ec)
    return proc_exe.parent_path();
  ec.clear();
#endif
  const fs::path exe = fs::weakly_canonical(argv0, ec);
  return ec ? fs::current_path() : exe.parent_path();
}

// Configure Dolphin.ini [Core]:
// - SIDevice0..3 = 6 (GameCube controllers on all 4 ports for 1-4P / 8P)
// - SlotA = 8 (MemoryCardFolder) if unset
// - SlotB = 4 (EXIDeviceType::Microphone -> system/Windows default mic via Cubeb)
//           or 255 (EXIDeviceType::None) when --no-mic is passed.
void EnsureDolphinCoreDevices(const fs::path &user_directory, bool enable_mic) {
  const fs::path dolphin_ini = user_directory / "Config" / "Dolphin.ini";
  std::error_code ec;
  fs::create_directories(dolphin_ini.parent_path(), ec);

  std::vector<std::string> lines;
  if (std::ifstream in(dolphin_ini); in) {
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      lines.push_back(std::move(line));
    }
  }

  const std::string slot_b_line =
      enable_mic ? "SlotB = 4" : "SlotB = 255";

  bool in_core = false;
  bool has_core_section = false;
  std::size_t core_insert_pos = lines.size();
  bool found_si[4] = {false, false, false, false};
  bool found_slot_a = false;
  bool found_slot_b = false;
  bool found_cpu_thread = false;

  const auto key_matches = [](const std::string &line,
                              std::string_view key) -> bool {
    return line.starts_with(key) &&
           (line.size() == key.size() || line[key.size()] == ' ' ||
            line[key.size()] == '=');
  };

  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string &l = lines[i];
    if (!l.empty() && l.front() == '[') {
      if (in_core)
        core_insert_pos = i;
      in_core = (l == "[Core]");
      if (in_core)
        has_core_section = true;
      continue;
    }
    if (!in_core)
      continue;
    for (int p = 0; p < 4; ++p) {
      const std::string key = "SIDevice" + std::to_string(p);
      if (key_matches(l, key)) {
        lines[i] = key + " = 6";
        found_si[p] = true;
      }
    }
    if (key_matches(l, "SlotA")) {
      found_slot_a = true;
    } else if (key_matches(l, "SlotB")) {
      lines[i] = slot_b_line;
      found_slot_b = true;
    } else if (key_matches(l, "CPUThread")) {
      found_cpu_thread = true;
    }
  }
  if (in_core)
    core_insert_pos = lines.size();

  if (!has_core_section) {
    lines.push_back("[Core]");
    core_insert_pos = lines.size();
  }
  std::vector<std::string> to_add;
  for (int p = 0; p < 4; ++p) {
    if (!found_si[p])
      to_add.push_back("SIDevice" + std::to_string(p) + " = 6");
  }
  if (!found_slot_a)
    to_add.push_back("SlotA = 8");
  if (!found_slot_b)
    to_add.push_back(slot_b_line);
  if (!found_cpu_thread)
    to_add.push_back("CPUThread = True");

  if (!to_add.empty())
    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(core_insert_pos),
                 to_add.begin(), to_add.end());

  std::ofstream out(dolphin_ini, std::ios::trunc);
  for (const std::string &l : lines)
    out << l << '\n';

  // Migrate legacy {data}/GameSettings/GP7E01.ini that shadowed Sys/GameSettings/GP7E01.ini
  // with EFBAccessEnable = True so bundled Video_Hacks / Video_Settings take effect.
  const fs::path local_game_ini = user_directory / "GameSettings" / "GP7E01.ini";
  if (std::ifstream gin(local_game_ini); gin) {
    const std::string contents((std::istreambuf_iterator<char>(gin)),
                               std::istreambuf_iterator<char>());
    if (contents.find("EFBAccessEnable = True") != std::string::npos) {
      std::string idle_pc_line = "StaticRecompIdlePC = 0x800A5248";
      std::istringstream iss(contents);
      std::string line;
      while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r')
          line.pop_back();
        if (line.starts_with("StaticRecompIdlePC")) {
          idle_pc_line = line;
          break;
        }
      }
      gin.close();
      std::ofstream gout(local_game_ini, std::ios::trunc);
      if (gout)
        gout << "# GP7E01 - Mario Party 7 (USA)\n[Core]\n"
             << idle_pc_line << '\n';
    }
  }
}

// Name of the 16:9 Gecko code shipped in Sys/GameSettings/GP7E01.ini.
constexpr std::string_view kWidescreenCodeName = "$16:9 Widescreen";

std::string TrimAscii(std::string_view text) {
  const auto first = text.find_first_not_of(" \t\r");
  if (first == std::string_view::npos)
    return {};
  const auto last = text.find_last_not_of(" \t\r");
  return std::string(text.substr(first, last - first + 1));
}

// The overlay library's stamp, for the netplay check. Empty if there is none.
std::string OverlayLibraryStamp(const fs::path &library) {
  fs::path stamp_file = library;
  stamp_file.replace_extension(".version");
  std::ifstream in(stamp_file);
  std::string stamp;
  std::getline(in, stamp);
  return TrimAscii(stamp);
}

// True if the user's GameSettings/GP7E01.ini enables a code other than 16:9.
bool HasOtherCheats(const fs::path &user_directory) {
  std::ifstream in(user_directory / "GameSettings" / "GP7E01.ini");
  bool in_enabled = false;
  for (std::string line; std::getline(in, line);) {
    const std::string trimmed = TrimAscii(line);
    if (trimmed.starts_with('['))
      in_enabled = trimmed == "[Gecko_Enabled]" || trimmed == "[ActionReplay_Enabled]";
    else if (in_enabled && trimmed.starts_with('$') && trimmed != kWidescreenCodeName)
      return true;
  }
  return false;
}

// Adds or removes the 16:9 code from [Gecko_Enabled] in the user's
// GameSettings/GP7E01.ini, leaving every other line (idle PC, user codes)
// untouched. The file is only rewritten when something changes.
void ConfigureWidescreenCode(const fs::path &user_directory, bool enable) {
  const fs::path ini_path = user_directory / "GameSettings" / "GP7E01.ini";
  std::vector<std::string> lines;
  if (std::ifstream in(ini_path); in) {
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      lines.push_back(std::move(line));
    }
  }

  bool changed = false;
  bool in_enabled = false;
  std::optional<std::size_t> enabled_header;
  bool present = false;
  for (std::size_t i = 0; i < lines.size();) {
    const std::string trimmed = TrimAscii(lines[i]);
    if (trimmed.starts_with('[')) {
      in_enabled = trimmed == "[Gecko_Enabled]";
      if (in_enabled && !enabled_header)
        enabled_header = i;
    } else if (in_enabled && trimmed == kWidescreenCodeName) {
      if (enable && !present) {
        present = true;
      } else {
        lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
        changed = true;
        continue;
      }
    }
    ++i;
  }

  if (enable && !present) {
    if (enabled_header) {
      lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(*enabled_header + 1),
                   std::string(kWidescreenCodeName));
    } else {
      lines.emplace_back("[Gecko_Enabled]");
      lines.emplace_back(kWidescreenCodeName);
    }
    changed = true;
  }
  if (!changed)
    return;

  std::error_code ec;
  fs::create_directories(ini_path.parent_path(), ec);
  std::ofstream out(ini_path, std::ios::trunc);
  if (!out) {
    std::cerr << "warning: can't update " << PathToString(ini_path) << '\n';
    return;
  }
  for (const std::string &line : lines)
    out << line << '\n';
}

// Restores the graphics options to their defaults (backend, window mode and
// controller/netplay settings are kept).
void ResetGraphicsSettings(moderngekko::frontend::ConfigResult &frontend_config) {
  const moderngekko::frontend::ConfigResult defaults;
  frontend_config.resolution = "1280x720";
  frontend_config.dolphin_scale = 2;
  frontend_config.vsync = defaults.vsync;
  frontend_config.shader_mode = defaults.shader_mode;
  frontend_config.aspect_ratio = defaults.aspect_ratio;
  frontend_config.antialiasing = defaults.antialiasing;
  frontend_config.anisotropic_filtering = defaults.anisotropic_filtering;
  frontend_config.scaling_filter = defaults.scaling_filter;
  frontend_config.show_fps_in_title = defaults.show_fps_in_title;
}

void ApplyGraphicsOptions(const moderngekko::frontend::ConfigResult &frontend_config,
                          moderngekko::GraphicsSettings &graphics) {
  graphics.aspect_ratio = frontend_config.aspect_ratio;
  const std::string &aa = frontend_config.antialiasing;
  graphics.ssaa = aa.starts_with("ssaa");
  graphics.antialiasing_samples = 1;
  if (aa.size() == 5 && (aa.starts_with("msaa") || aa.starts_with("ssaa")))
    graphics.antialiasing_samples = static_cast<unsigned int>(aa[4] - '0');
  const std::string &af = frontend_config.anisotropic_filtering;
  if (af == "1x")
    graphics.anisotropy_log2 = 0;
  else if (af == "2x")
    graphics.anisotropy_log2 = 1;
  else if (af == "4x")
    graphics.anisotropy_log2 = 2;
  else if (af == "8x")
    graphics.anisotropy_log2 = 3;
  else if (af == "16x")
    graphics.anisotropy_log2 = 4;
  graphics.output_resampling = frontend_config.scaling_filter;
}

std::vector<std::string> DetectConnectedSdlGamepads() {
  SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");
  SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "1");
  SDL_SetHint("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD", "1");

  std::vector<std::string> pads;
  if (!SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK))
    return pads;
  SDL_UpdateJoysticks();
  std::unordered_map<std::string, int> counts;
  int count = 0;
  if (SDL_JoystickID *ids = SDL_GetJoysticks(&count)) {
    for (int i = 0; i < count && pads.size() < 4; ++i) {
      const bool is_pad = SDL_IsGamepad(ids[i]);
      const char *raw = is_pad ? SDL_GetGamepadNameForID(ids[i])
                               : SDL_GetJoystickNameForID(ids[i]);
      const std::string name = (raw && *raw) ? raw : "Unknown Controller";
      const int dev_id = counts[name]++;
      if (is_pad)
        pads.push_back("SDL/" + std::to_string(dev_id) + "/" + name);
    }
    SDL_free(ids);
  }
  SDL_Quit();
  return pads;
}

void WriteFullPadBindings(std::ofstream &out, const std::string &device) {
  out << "Device = " << device << '\n';
  if (device == kKeyboardDevice) {
    out << "Buttons/A = Z\n"
           "Buttons/B = X\n"
           "Buttons/X = C\n"
           "Buttons/Y = V\n"
           "Buttons/Z = LSHIFT\n"
           "Buttons/Start = RETURN\n"
           "Main Stick/Up = W | UP\n"
           "Main Stick/Down = S | DOWN\n"
           "Main Stick/Left = A | LEFT\n"
           "Main Stick/Right = D | RIGHT\n"
           "Main Stick/Calibration = 100.00\n"
           "C-Stick/Up = I\n"
           "C-Stick/Down = K\n"
           "C-Stick/Left = J\n"
           "C-Stick/Right = L\n"
           "C-Stick/Calibration = 100.00\n"
           "Triggers/L = Q\n"
           "Triggers/R = E\n"
           "Triggers/L-Analog = Q\n"
           "Triggers/R-Analog = E\n"
           "D-Pad/Up = T\n"
           "D-Pad/Down = G\n"
           "D-Pad/Left = F\n"
           "D-Pad/Right = H\n"
           "Microphone/Button = M\n";
  } else {
    out << "Buttons/A = `Button A`\n"
           "Buttons/B = `Button B`\n"
           "Buttons/X = `Button X`\n"
           "Buttons/Y = `Button Y`\n"
           "Buttons/Z = `Shoulder R`\n"
           "Buttons/Start = Start\n"
           "Main Stick/Up = `Left Y+`\n"
           "Main Stick/Down = `Left Y-`\n"
           "Main Stick/Left = `Left X-`\n"
           "Main Stick/Right = `Left X+`\n"
           "Main Stick/Calibration = 100.00\n"
           "C-Stick/Up = `Right Y+`\n"
           "C-Stick/Down = `Right Y-`\n"
           "C-Stick/Left = `Right X-`\n"
           "C-Stick/Right = `Right X+`\n"
           "C-Stick/Calibration = 100.00\n"
           "Triggers/L = `Trigger L`\n"
           "Triggers/R = `Trigger R`\n"
           "Triggers/L-Analog = `Trigger L`\n"
           "Triggers/R-Analog = `Trigger R`\n"
           "D-Pad/Up = `Pad N`\n"
           "D-Pad/Down = `Pad S`\n"
           "D-Pad/Left = `Pad W`\n"
           "D-Pad/Right = `Pad E`\n"
           "Rumble/Motor = `Motor L` | `Motor R`\n"
           "Microphone/Button = Back | `Shoulder L`\n";
  }
}

void EnsureLocalMultiplayerPads(const fs::path &user_directory,
                                bool force_refresh) {
  const fs::path pad_ini = user_directory / "Config" / "GCPadNew.ini";
  std::error_code ec;

  if (!force_refresh && fs::is_regular_file(pad_ini, ec)) {
    std::ifstream check_in(pad_ini);
    std::string contents((std::istreambuf_iterator<char>(check_in)),
                         std::istreambuf_iterator<char>());
    if (contents.find("Device =") != std::string::npos) {
      if (contents.find("Microphone/Button") == std::string::npos) {
        // Preserve user/launcher controller bindings while adding Mic button.
        std::ofstream append_out(pad_ini, std::ios::trunc);
        std::istringstream iss(contents);
        std::string line;
        std::string cur_dev;
        while (std::getline(iss, line)) {
          if (!line.empty() && line.back() == '\r')
            line.pop_back();
          append_out << line << '\n';
          if (line.starts_with("Device = ")) {
            cur_dev = line.substr(9);
            append_out << (cur_dev == kKeyboardDevice
                               ? "Microphone/Button = M\n"
                               : "Microphone/Button = Back | `Shoulder L`\n");
          }
        }
      }
      return;
    }
  }

  // Note: Never call SDL_Init()/SDL_Quit() in-process right before
  // Runtime::Create(), because tearing down SDL3 before Dolphin initializes its
  // Win32 window/HID layer can wedge startup. MP7RecompPrepare (separate
  // process) handles full SDL3 multi-gamepad auto-detection during setup; here
  // we write a safe zero-SDL fallback profile so first-boot always works.
  fs::create_directories(pad_ini.parent_path(), ec);
  std::ofstream out(pad_ini, std::ios::trunc);
  if (!out)
    return;

#if defined(_WIN32)
  out << "[GCPad1]\n";
  WriteFullPadBindings(out, kKeyboardDevice);
  out << "[GCPad2]\n"
      << "Device = " << kKeyboardDevice << '\n'
      << "Microphone/Button = M\n"
      << "[GCPad3]\n[GCPad4]\n";
#else
  out << "[GCPad1]\n[GCPad2]\n[GCPad3]\n[GCPad4]\n";
#endif
}

std::string ReadPad1Device(const fs::path &pad_ini) {
  std::ifstream in(pad_ini);
  if (!in)
    return {};
  bool in_pad1 = false;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (!line.empty() && line.front() == '[') {
      if (in_pad1)
        break;
      in_pad1 = (line == "[GCPad1]");
      continue;
    }
    if (!in_pad1)
      continue;
    constexpr std::string_view kPrefix = "Device = ";
    if (line.starts_with(kPrefix)) {
      std::string dev = line.substr(kPrefix.size());
      while (!dev.empty() && (dev.back() == ' ' || dev.back() == '\t'))
        dev.pop_back();
      return dev;
    }
  }
  return {};
}

void AutoBindConnectedSdlPads(const fs::path &user_directory,
                              bool force_refresh) {
  if (!Pad::IsInitialized() || !g_controller_interface.IsInit())
    return;

  std::vector<std::string> sdl_pads;
  for (const std::string &dev : g_controller_interface.GetAllDeviceStrings()) {
    if (dev.starts_with("SDL/")) {
      sdl_pads.push_back(dev);
      if (sdl_pads.size() == 4)
        break;
    }
  }
  if (sdl_pads.empty())
    return;

  const fs::path pad_ini = user_directory / "Config" / "GCPadNew.ini";
  const std::string pad1_device = ReadPad1Device(pad_ini);
  bool pad1_connected = false;
  if (!pad1_device.empty()) {
    ciface::Core::DeviceQualifier q;
    q.FromString(pad1_device);
    pad1_connected = g_controller_interface.HasConnectedDevice(q);
  }

  if (!force_refresh && !pad1_device.empty() &&
      pad1_device != kKeyboardDevice && pad1_connected) {
    return;
  }

  std::error_code ec;
  fs::create_directories(pad_ini.parent_path(), ec);
  {
    std::ofstream out(pad_ini, std::ios::trunc);
    if (!out)
      return;
    for (std::size_t i = 0; i < 4; ++i) {
      out << "[GCPad" << (i + 1) << "]\n";
      if (i < sdl_pads.size()) {
        WriteFullPadBindings(out, sdl_pads[i]);
      } else if (i == 1 && sdl_pads.size() == 1) {
        out << "Device = " << sdl_pads[0] << '\n'
            << "Microphone/Button = Back | `Shoulder L`\n";
      }
    }
  }

  Pad::LoadConfig();
  std::cout << "multiplayer: auto-bound " << sdl_pads.size()
            << " SDL controller(s): ";
  for (std::size_t i = 0; i < sdl_pads.size(); ++i)
    std::cout << (i ? ", " : "") << "P" << (i + 1) << "=" << sdl_pads[i];
  std::cout << '\n';
}

int RunMain(int argc, char **argv) {
#if defined(_WIN32)
  if (!std::getenv("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD"))
    _putenv_s("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD", "1");
#else
  setenv("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD", "1", 0);
#endif
  moderngekko::RuntimeConfig config;
  config.user_directory = DefaultUserDirectory();
  const fs::path executable_directory = ExecutableDirectory(argv[0]);
#ifdef MODERNGEKKO_DEFAULT_WINDOW_TITLE
  config.window_title = MODERNGEKKO_DEFAULT_WINDOW_TITLE;
#endif
  fs::path module_path;
  bool use_default_mods = true;
  bool auto_controllers = false;
  bool enable_mic = true;
  bool netplay_menu = false;
  bool reset_graphics = false;
  fs::path coverage_report;
  fs::path native_overlays;
  bool no_fallback = false;
  mp7::hle::Options native_io;
  fs::path replay_script;
  fs::path replay_output;
  std::string start_target;
  int start_players = 1;
  std::optional<moderngekko::frontend::NetplayRole> netplay_role;
  std::string netplay_address;
  std::optional<std::uint16_t> netplay_port;
  std::string netplay_nickname;
  std::string netplay_buffer;
  std::vector<std::string> netplay_controllers;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const auto value = [&](const char *option) -> const char * {
      if (i + 1 >= argc) {
        std::cerr << option << " requires a value\n";
        std::exit(2);
      }
      return argv[++i];
    };
    if (arg == "--game")
      config.game_root = value("--game");
    else if (arg == "--module")
      module_path = value("--module");
    else if (arg == "--user-dir")
      config.user_directory = value("--user-dir");
    else if (arg == "--title")
      config.window_title = value("--title");
    else if (arg == "--load-state") {
      fs::path state = StringToPath(value("--load-state"));
      if (!fs::is_regular_file(state)) {
        std::cerr << "savestate not found: " << PathToString(state) << '\n';
        return 2;
      }
      config.load_state_path = std::move(state);
    } else if (arg == "--graphics")
      config.graphics.backend = value("--graphics");
    else if (arg == "--audio")
      config.audio.backend = value("--audio");
    else if (arg == "--mods")
      config.mod_directories.emplace_back(value("--mods"));
    else if (arg == "--no-mods")
      use_default_mods = false;
    else if (arg == "-X11" || arg == "--x11")
      config.window_system = moderngekko::WindowSystem::X11;
    else if (arg == "--wayland")
      config.window_system = moderngekko::WindowSystem::Wayland;
    else if (arg == "--mute")
      config.audio.mute = true;
    else if (arg == "--mic")
      enable_mic = true;
    else if (arg == "--no-mic")
      enable_mic = false;
    else if (arg == "--automation-dir")
      config.automation.directory = value("--automation-dir");
    else if (arg == "--headless")
      config.headless = true;
    else if (arg == "--allow-interpreter")
      config.allow_interpreter = true;
    else if (arg == "--auto-controllers")
      auto_controllers = true;
    else if (arg == "--cache-affinity" || arg == "--no-cache-affinity")
      ;
    else if (arg == "--netplay-menu")
      netplay_menu = true;
    else if (arg == "--netplay-host")
      netplay_role = moderngekko::frontend::NetplayRole::Host;
    else if (arg == "--netplay-join") {
      netplay_role = moderngekko::frontend::NetplayRole::Join;
      netplay_address = value("--netplay-join");
    } else if (arg == "--netplay-port") {
      const std::string port_value = value("--netplay-port");
      unsigned int port = 0;
      const auto parsed = std::from_chars(
          port_value.data(), port_value.data() + port_value.size(), port);
      if (parsed.ec != std::errc{} ||
          parsed.ptr != port_value.data() + port_value.size() || port == 0 ||
          port > 65535) {
        std::cerr << "--netplay-port must be between 1 and 65535\n";
        return 2;
      }
      netplay_port = static_cast<std::uint16_t>(port);
    } else if (arg == "--nickname")
      netplay_nickname = value("--nickname");
    else if (arg == "--buffer")
      netplay_buffer = value("--buffer");
    else if (arg == "--controller")
      netplay_controllers.emplace_back(value("--controller"));
    else if (arg == "--reset-graphics")
      reset_graphics = true;
    else if (arg == "--native-overlays")
      native_overlays = StringToPath(value("--native-overlays"));
    else if (arg == "--no-fallback")
      no_fallback = true;
    else if (arg == "--native-io") {
      std::string parts_error;
      if (!mp7::hle::ParseSubsystems(value("--native-io"), &native_io, &parts_error)) {
        std::cerr << "--native-io: " << parts_error << '\n';
        return 2;
      }
    } else if (arg == "--coverage-report")
      coverage_report = StringToPath(value("--coverage-report"));
    else if (arg == "--replay")
      replay_script = StringToPath(value("--replay"));
    else if (arg == "--replay-out")
      replay_output = StringToPath(value("--replay-out"));
    else if (arg == "--start-at")
      start_target = value("--start-at");
    else if (arg == "--start-players") {
      const std::string_view count = value("--start-players");
      if (count.size() != 1 || count[0] < '0' || count[0] > '8') {
        std::cerr << "--start-players must be between 0 and 8\n";
        return 2;
      }
      start_players = count[0] - '0';
    }
    else if (arg == "--help" || arg == "-h") {
      Usage();
      return 0;
    } else {
      std::cerr << "unknown option: " << arg << '\n';
      Usage();
      return 2;
    }
  }

  {
    std::string command_line;
    for (int i = 1; i < argc; ++i)
      command_line += std::string(" ") + argv[i];
    RunnerLog::Get().Open(config.user_directory / "Logs", command_line);
  }

  if (config.game_root.empty())
    config.game_root =
        ReadDefaultGame(config.user_directory, executable_directory);
  if (config.game_root.empty()) {
    std::cerr << "no game configured; use --game once or create "
              << (config.user_directory / "default-game.txt") << '\n';
    Usage();
    return 2;
  }

  std::error_code ec;
  fs::create_directories(config.user_directory / "Cache" / "Shaders", ec);

  auto frontend_config =
      moderngekko::frontend::LoadConfig(config.user_directory, true);
  if (!frontend_config) {
    std::cerr << "invalid config.ini: " << frontend_config.error << '\n';
    return 1;
  }
  if (reset_graphics) {
    ResetGraphicsSettings(frontend_config);
    std::string reset_error;
    if (moderngekko::frontend::SaveConfig(config.user_directory, frontend_config,
                                          &reset_error))
      std::cout << "graphics: settings restored to defaults\n";
    else
      std::cerr << "graphics: couldn't save defaults: " << reset_error << '\n';
  }
  config.graphics.internal_resolution_scale = frontend_config.dolphin_scale;
  if (config.graphics.backend.empty())
    config.graphics.backend = frontend_config.graphics_backend;
#if !defined(_WIN32)
  if (config.graphics.backend == "D3D12" || config.graphics.backend == "D3D" ||
      config.graphics.backend == "D3D11") {
#if defined(__APPLE__)
    config.graphics.backend = "Metal";
#else
    config.graphics.backend = "Vulkan";
#endif
  }
#endif
#if !defined(__APPLE__)
  if (config.graphics.backend == "Metal")
    config.graphics.backend = "Vulkan";
#endif
  config.graphics.vsync = frontend_config.vsync;
  config.graphics.shader_mode = frontend_config.shader_mode;
  config.graphics.show_fps = frontend_config.show_fps_in_title;
  ApplyGraphicsOptions(frontend_config, config.graphics);
  config.fullscreen = frontend_config.fullscreen;
  config.show_fps_in_title = frontend_config.show_fps_in_title;
  if (use_default_mods) {
    config.mod_directories.push_back(executable_directory / "Mods");
    config.mod_directories.push_back(config.user_directory / "Mods");
  }

  const auto inspected = moderngekko::InspectGame(config.game_root);
  if (!inspected) {
    std::cerr << "invalid game: " << inspected.error << '\n';
    return 2;
  }
#ifdef MODERNGEKKO_REQUIRED_DISC_ID
  if (inspected.metadata->disc_id != MODERNGEKKO_REQUIRED_DISC_ID) {
    std::cerr << "unsupported disc ID: expected " MODERNGEKKO_REQUIRED_DISC_ID
                 ", got "
              << inspected.metadata->disc_id << '\n';
    return 2;
  }
#endif

  if (module_path.empty()) {
    if (const char *env = std::getenv("STATICRECOMP_MODULE"))
      module_path = env;
    else {
      const std::string module_name =
          "g" + inspected.metadata->disc_id + "_recomp" + LibrarySuffix();
      const auto bundled = executable_directory / module_name;
      const auto user_module =
          config.user_directory / "StaticRecompModules" / module_name;
      if (fs::is_regular_file(bundled))
        module_path = bundled;
      else if (fs::is_regular_file(user_module))
        module_path = user_module;
    }
  }
  if (no_fallback && (module_path.empty() || !fs::is_regular_file(module_path))) {
    std::cerr << "--no-fallback needs a recompiled module; run setup first\n";
    return kNativeCodeMissing;
  }
  // Setup puts the library there. It doesn't leave one that doesn't fit the module.
  // In netplay the other player may not have it, and it counts cycles differently,
  // so netplay uses it only when the player opts in and the netplay check compares
  // the library's stamp: a player without the same library is then refused.
  const bool wants_netplay = netplay_menu || netplay_role.has_value();
  const bool netplay_overlays = frontend_config.netplay_native_overlays;
  if (native_overlays.empty() && !module_path.empty() && frontend_config.native_overlays &&
      (!wants_netplay || netplay_overlays)) {
    const std::string name = "g" + inspected.metadata->disc_id + "_overlays" + LibrarySuffix();
    for (const fs::path &folder : {config.user_directory / "StaticRecompModules",
                                   module_path.parent_path()}) {
      if (fs::is_regular_file(folder / name)) {
        native_overlays = folder / name;
        break;
      }
    }
    if (wants_netplay && !native_overlays.empty() &&
        OverlayLibraryStamp(native_overlays).empty()) {
      std::cout << "netplay: the overlay library has no stamp; boards and minigames use "
                   "the JIT\n";
      native_overlays.clear();
    }
  }
  // Any library in netplay, also one given with --native-overlays, goes into the
  // netplay check, so a player whose library differs (or who has none) is refused.
  if (wants_netplay && !native_overlays.empty()) {
    std::string stamp = OverlayLibraryStamp(native_overlays);
    if (stamp.empty())
      stamp = "unstamped size=" + std::to_string(fs::file_size(native_overlays, ec));
    // 16:9 stays off in netplay, so no patch set is active.
    const std::string extra = "overlays=" + stamp + ";patchset=none";
#if defined(_WIN32)
    _putenv_s(MODERNGEKKO_NETPLAY_EXTRA_FINGERPRINT_ENV, extra.c_str());
#else
    setenv(MODERNGEKKO_NETPLAY_EXTRA_FINGERPRINT_ENV, extra.c_str(), 1);
#endif
    std::cout << "netplay: boards and minigames use the overlay library\n";
  }
  if (!native_overlays.empty()) {
    if (module_path.empty() || !fs::is_regular_file(native_overlays)) {
      std::cerr << "--native-overlays needs a recompiled module and an existing library\n";
      return 2;
    }
    StaticRecompOverlays::Configure(PathToString(fs::absolute(native_overlays)));
  }
  if (no_fallback) {
    StaticRecompCoverage::RequireNative([] {
      s_fallback_used = true;
      s_stop_requested = 1;
    });
  }
  if (!coverage_report.empty()) {
    if (module_path.empty()) {
      std::cerr << "--coverage-report needs a recompiled module; run setup first\n";
      return 2;
    }
    if (coverage_report.is_relative())
      coverage_report = config.user_directory / "Logs" / coverage_report;
    StaticRecompCoverage::Configure(coverage_report, config.game_root / "files");
  }
  if (!module_path.empty()) {
    config.module =
        moderngekko::ModuleSource::DynamicPath(std::move(module_path));
  } else {
    config.allow_interpreter = true;
    // Without a native gGP7E01_recomp module, use Dolphin's full-speed
    // JIT64/JITARM64 core (block linking enabled) instead of StaticRecomp's
    // fallback JIT (which disables block linking and calls
    // StaticRecompShouldYieldAt on every block transition).
#if defined(_WIN32)
    if (!std::getenv("MODERNGEKKO_STATICRECOMP"))
      _putenv_s("MODERNGEKKO_STATICRECOMP", "0");
#else
    setenv("MODERNGEKKO_STATICRECOMP", "0", 0);
#endif
    std::cout << "runtime: no local g" << inspected.metadata->disc_id
              << "_recomp module found; using full-speed JIT core\n";
  }

#if defined(__linux__) || defined(_WIN32)
  if (!config.headless && config.graphics.backend.empty())
    config.graphics.backend = "Vulkan";
#endif

  // Enable all 4 GameCube SI controller ports and Slot B Microphone (if enabled).
  // During headless tests without audio, avoid opening a host microphone stream.
  const bool active_mic = enable_mic && !config.headless && config.audio.backend != "Null";
  EnsureDolphinCoreDevices(config.user_directory, active_mic);

  // True 16:9 uses the game patch from Sys/GameSettings/GP7E01.ini, which
  // re-frames the 3D camera and moves the HUD out to the new edges. Netplay
  // keeps both players on unpatched 4:3 so their game memory stays identical.
  const bool netplay = netplay_menu || netplay_role.has_value();
  bool widescreen = config.graphics.aspect_ratio == "16:9";
  if (widescreen && netplay) {
    std::cout << "graphics: 16:9 is off during netplay; using 4:3\n";
    config.graphics.aspect_ratio = "4:3";
    widescreen = false;
  }
  // The overlay library can have the same patches as recompiled code. Then the
  // Gecko code, which needs the JIT, stays off.
  // Both use the same memory, so any other code the player enabled keeps the
  // Gecko version.
  const char *static_recomp = std::getenv("MODERNGEKKO_STATICRECOMP");
  const bool native_widescreen =
      widescreen && !(static_recomp && *static_recomp == '0') &&
      !HasOtherCheats(config.user_directory) &&
      StaticRecompOverlays::EnablePatchSet(std::string(kWidescreenCodeName.substr(1)));
  ConfigureWidescreenCode(config.user_directory, widescreen && !native_widescreen);
  config.graphics.enable_cheats = widescreen && !native_widescreen;

  // With --netplay-host or --netplay-join, --start-at is a test aid: both sides
  // must use the same target, and it changes only guest data at field ends.
  if (!start_target.empty() &&
      (netplay_menu || !replay_script.empty() || config.load_state_path)) {
    std::cerr << "--start-at doesn't work with --netplay-menu, --replay or --load-state\n";
    return 2;
  }

  if (netplay_menu && !netplay_role) {
    return moderngekko::frontend::RunNetplayMenu(std::move(config),
                                                 std::move(frontend_config));
  }

  if (netplay_role) {
    moderngekko::frontend::NetplayOptions options;
    options.role = *netplay_role;
    options.address = netplay_address.empty() ? frontend_config.netplay_address
                                              : netplay_address;
    options.port = netplay_port.value_or(frontend_config.netplay_port);
    options.nickname = netplay_nickname.empty()
                           ? frontend_config.netplay_nickname
                           : netplay_nickname;
    options.buffer = netplay_buffer.empty() ? frontend_config.netplay_buffer
                                            : netplay_buffer;
    if (!netplay_controllers.empty()) {
      options.controllers = netplay_controllers;
    } else {
      const auto connected = DetectConnectedSdlGamepads();
      if (!connected.empty()) {
        options.controllers = {connected.front()};
      } else {
        const auto existing =
            moderngekko::frontend::ReadConfiguredControllers(
                config.user_directory);
        if (!existing.empty())
          options.controllers = {existing.front()};
        else
          options.controllers = {kKeyboardDevice};
      }
    }
    frontend_config.netplay_address = options.address;
    frontend_config.netplay_port = options.port;
    frontend_config.netplay_nickname = options.nickname;
    frontend_config.netplay_buffer = options.buffer;
    frontend_config.controllers = options.controllers;
    frontend_config.controller = options.controllers.front();
    std::string save_error;
    moderngekko::frontend::SaveConfig(config.user_directory, frontend_config,
                                      &save_error);
    std::unique_ptr<mp7::StartAt> netplay_start;
    if (!start_target.empty()) {
      netplay_start = std::make_unique<mp7::StartAt>(start_target, start_players);
      options.on_runtime_created = [&netplay_start] { netplay_start->Attach([] {}); };
    }
    return moderngekko::frontend::RunNetplayLobby(
        std::move(config), std::move(frontend_config), std::move(options));
  }

  EnsureLocalMultiplayerPads(config.user_directory, auto_controllers);

  // Initialize Recomp Achievements (safe no-op outside RecompLauncher).
  rl_ach_set_info("mp7-recomp", MP7_RECOMP_VERSION);
  const int ach_connected = rl_ach_init("gc", ReadGameCubeRam, nullptr);
  if (config.load_state_path)
    rl_ach_casual("savestate");
  if (!start_target.empty())
    rl_ach_casual("start-at");

  std::unique_ptr<mp7::StartAt> start_at;
  if (!start_target.empty())
    start_at = std::make_unique<mp7::StartAt>(start_target, start_players);

  std::unique_ptr<mp7::Replay> replay;
  if (!replay_script.empty() || !replay_output.empty()) {
    std::string replay_error = "--replay and --replay-out go together";
    if (!replay_script.empty() && !replay_output.empty())
      replay = mp7::Replay::Load(replay_script, replay_output, &replay_error);
    if (!replay) {
      rl_ach_shutdown();
      std::cerr << replay_error << '\n';
      return 2;
    }
  }

  std::string native_io_error;
  if (!mp7::hle::ParseSubsystems(frontend_config.native_io, &native_io, &native_io_error))
    std::cerr << "config.ini: native_io: " << native_io_error << '\n';
  // The soft reset otherwise leaves recompiled code for a program on the disc.
  if (!native_overlays.empty())
    native_io.restart = true;
  // Netplay stays on the emulated hardware, which keeps both sides in step.
  native_io.game_root = config.game_root;
  native_io.user_directory = config.user_directory;
  mp7::hle::Install(std::move(native_io));

  auto created = moderngekko::Runtime::Create(std::move(config));
  if (!created) {
    rl_ach_shutdown();
    std::cerr << "initialization failed: " << created.error->message << '\n';
    return 1;
  }
  std::cout << "audio backend: " << created.runtime->GetConfig().audio.backend
            << (active_mic ? " (Slot B GameCube Microphone enabled)\n" : "\n");

  const fs::path user_dir = created.runtime->GetConfig().user_directory;
  const bool is_headless = created.runtime->GetConfig().headless;
  std::atomic<bool> devices_dirty{false};
  Common::EventHook devices_changed_hook;
  if (!is_headless) {
    AutoBindConnectedSdlPads(user_dir, auto_controllers);
    devices_changed_hook =
        g_controller_interface.RegisterDevicesChangedCallback([&devices_dirty] {
          devices_dirty.store(true, std::memory_order_relaxed);
        });
  }

  std::signal(SIGINT, HandleStopSignal);
  std::signal(SIGTERM, HandleStopSignal);
  std::jthread signal_watcher([&](std::stop_token stop_token) {
    while (!stop_token.stop_requested()) {
      if (s_stop_requested) {
        s_stop_requested = 0;
        created.runtime->RequestStop();
        return;
      }
      if (!is_headless &&
          devices_dirty.exchange(false, std::memory_order_relaxed)) {
        AutoBindConnectedSdlPads(user_dir, false);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  });

  // Poll Recomp Achievements at ~60 Hz while the game runs.
  std::jthread ach_poller([ach_connected](std::stop_token stop_token) {
    if (!ach_connected && !std::getenv("RL_ACH_TEST"))
      return;
    while (!stop_token.stop_requested()) {
      rl_ach_frame();
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
  });

  if (replay)
    replay->Attach([] { s_stop_requested = 1; });
  if (start_at)
    start_at->Attach([] { s_stop_requested = 1; });
  const moderngekko::RuntimeRunResult result = created.runtime->Run();
  const bool replay_ok = !replay || replay->Finish();
  const bool start_ok = !start_at || start_at->Finish();
  ach_poller.request_stop();
  ach_poller.join();
  signal_watcher.request_stop();
  signal_watcher.join();
  devices_changed_hook = {};
  rl_ach_shutdown();
  if (result.error) {
    std::cerr << "runtime failed: " << result.error->message << '\n';
    return 1;
  }
  if (s_fallback_used)
    return kNativeCodeMissed;
  return replay_ok && start_ok ? 0 : kNotReached;
}

void PinProcessToLargestCache(int argc, char **argv) {
  std::optional<bool> explicit_flag;
  if (const char *env = std::getenv("MODERNGEKKO_CACHE_AFFINITY")) {
    if (moderngekko::frontend::AffinityEnabled(env))
      explicit_flag = true;
    else if (env[0] == '0' && env[1] == '\0')
      explicit_flag = false;
  }
  for (int i = 1; i < argc; i++) {
    const std::string_view arg(argv[i]);
    if (arg == "--cache-affinity")
      explicit_flag = true;
    else if (arg == "--no-cache-affinity")
      explicit_flag = false;
  }
  if (explicit_flag && !*explicit_flag)
    return;
#if defined(_WIN32)
  DWORD length = 0;
  GetLogicalProcessorInformationEx(RelationCache, nullptr, &length);
  if (length == 0)
    return;
  std::vector<char> buffer(length);
  if (!GetLogicalProcessorInformationEx(
          RelationCache,
          reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(
              buffer.data()),
          &length))
    return;
  bool should_pin = explicit_flag.value_or(false);
  if (!explicit_flag) {
    DWORD min_l3 = UINT32_MAX;
    DWORD max_l3 = 0;
    int domains = 0;
    KAFFINITY max_mask = 0;
    const char *base = buffer.data();
    for (std::size_t off = 0;
         off + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= length;) {
      const auto *entry =
          reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(
              base + off);
      if (entry->Size == 0)
        break;
      if (entry->Relationship == RelationCache && entry->Cache.Level == 3) {
        ++domains;
        min_l3 = std::min(min_l3, entry->Cache.CacheSize);
        if (entry->Cache.CacheSize > max_l3) {
          max_l3 = entry->Cache.CacheSize;
          max_mask = entry->Cache.GroupMask.Mask;
        }
      }
      off += entry->Size;
    }
    should_pin = (domains > 1 && max_l3 > min_l3 &&
                  std::popcount(static_cast<unsigned long long>(max_mask)) >= 12);
  }
  if (!should_pin)
    return;
  const moderngekko::frontend::CacheDomain domain =
      moderngekko::frontend::LargestSharedCache(buffer.data(), length);
  if (domain && moderngekko::frontend::ApplyCacheDomain(GetCurrentProcess(), domain).affinity_set)
    std::cout << "perf: pinned process to largest L3 cache domain\n";
#elif defined(__linux__)
  if (!explicit_flag.value_or(false))
    return;
  const moderngekko::frontend::CacheDomain domain =
      moderngekko::frontend::LargestSharedCache();
  if (domain && moderngekko::frontend::ApplyCacheDomain(0, domain).affinity_set)
    std::cout << "perf: pinned process to largest L3 cache domain\n";
#endif
}
} // namespace

int main(int argc, char **argv) {
  RunnerLog::Get().Start();
  int code = 1;
  try {
    PinProcessToLargestCache(argc, argv);
    code = RunMain(argc, argv);
  } catch (const std::exception &error) {
    std::cerr << "fatal error: " << error.what() << '\n';
  } catch (...) {
    std::cerr << "fatal error: unknown exception\n";
  }
  RunnerLog::Get().Finish(code);
  return code;
}
