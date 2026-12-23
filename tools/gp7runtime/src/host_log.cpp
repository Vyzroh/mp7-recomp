#include "host_log.hpp"
#include "save_paths.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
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
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace gp7 {
namespace {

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

unsigned long ProcessId() {
#if defined(_WIN32)
  return GetCurrentProcessId();
#else
  return static_cast<unsigned long>(getpid());
#endif
}

std::string DetectHomeDir() {
#if defined(_WIN32)
  const wchar_t *env = _wgetenv(L"USERPROFILE");
  if (!env || !*env)
    return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, env, -1, nullptr, 0, nullptr, nullptr);
  if (size <= 1)
    return {};
  std::string h(static_cast<std::size_t>(size - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, env, -1, h.data(), size, nullptr, nullptr);
#else
  const char *env = std::getenv("HOME");
  if (!env || !*env)
    return {};
  std::string h(env);
#endif
  while (h.size() > 1 && (h.back() == '/' || h.back() == '\\'))
    h.pop_back();
  return h;
}

bool CaseInsensitiveMatch(char a, char b) {
#if defined(_WIN32)
  return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
#else
  return a == b;
#endif
}

bool SepMatch(char a, char b) {
  if ((a == '/' || a == '\\') && (b == '/' || b == '\\'))
    return true;
  return CaseInsensitiveMatch(a, b);
}

std::string RedactHomeImpl(std::string_view text, std::string_view home) {
  if (home.empty() || text.size() < home.size())
    return std::string(text);
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    bool matched = false;
    if (i + home.size() <= text.size()) {
      matched = true;
      for (std::size_t j = 0; j < home.size(); ++j) {
        if (!SepMatch(text[i + j], home[j])) {
          matched = false;
          break;
        }
      }
      if (matched && i + home.size() < text.size()) {
        const char next = text[i + home.size()];
        if (next != '/' && next != '\\' && next != ' ' && next != '\t' && next != ')' &&
            next != ']' && next != '"' && next != '\'' && next != ',' && next != ';' &&
            next != ':' && next != '\r' && next != '\n')
          matched = false;
      }
    }
    if (matched) {
      out.push_back('~');
      i += home.size();
    } else {
      out.push_back(text[i]);
      ++i;
    }
  }
  return out;
}

// Opens for writing only if no other process is writing to it.
std::FILE *OpenUnshared(const std::filesystem::path &path) {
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

// Returns true if `path` exists and is currently held open/locked by another process.
bool IsFileHeldByOther(const std::filesystem::path &path) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec))
    return false;
#if defined(_WIN32)
  HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    const DWORD err = GetLastError();
    return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION;
  }
  CloseHandle(h);
  return false;
#else
  const int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0)
    return false;
  const bool locked = flock(fd, LOCK_EX | LOCK_NB) != 0;
  close(fd);
  return locked;
#endif
}

bool IsRotatedHostLog(const std::string &name) {
  return name == "host-1.log" || name == "host-2.log" || name == "host-3.log" ||
         name == "host-4.log" || name == "host-5.log";
}

bool IsPidHostLog(const std::string &name) {
  if (IsRotatedHostLog(name))
    return false;
  if (name.size() <= 9 || name.rfind("host-", 0) != 0 ||
      name.compare(name.size() - 4, 4, ".log") != 0)
    return false;
  for (std::size_t i = 5; i < name.size() - 4; ++i)
    if (!std::isdigit(static_cast<unsigned char>(name[i])))
      return false;
  return true;
}

void PrunePidLogs(const std::filesystem::path &logs, const std::string &keep_name) {
  namespace fs = std::filesystem;
  try {
    std::error_code ec;
    struct Entry {
      fs::path path;
      fs::file_time_type mtime;
      std::string name;
    };
    std::vector<Entry> entries;
    for (const auto &item : fs::directory_iterator(logs, ec)) {
      if (!item.is_regular_file(ec))
        continue;
      const std::string name = PathToUtf8(item.path().filename());
      if (!IsPidHostLog(name))
        continue;
      entries.push_back({item.path(), item.last_write_time(ec), name});
    }
    if (entries.size() <= 5)
      return;
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
      return a.mtime > b.mtime;
    });
    int kept = 0;
    for (const Entry &e : entries) {
      if (e.name == keep_name || kept < 5) {
        ++kept;
        continue;
      }
      fs::remove(e.path, ec);
    }
  } catch (...) {
    // Never let log pruning fail startup.
  }
}

void RotateHostLogs(const std::filesystem::path &logs) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::remove(logs / "host-5.log", ec);
  for (int i = 4; i >= 1; --i) {
    const fs::path src = logs / ("host-" + std::to_string(i) + ".log");
    const fs::path dst = logs / ("host-" + std::to_string(i + 1) + ".log");
    if (fs::exists(src, ec)) {
      fs::remove(dst, ec);
      fs::rename(src, dst, ec);
    }
  }
  const fs::path primary = logs / "host.log";
  if (fs::exists(primary, ec)) {
    fs::remove(logs / "host-1.log", ec);
    fs::rename(primary, logs / "host-1.log", ec);
  }
}

// Inspects the previous host.log before rotation to see if it exited cleanly.
struct PreviousSession {
  bool unexpected = false;
  std::string crash_file;
  std::vector<std::string> tail_lines;
};

PreviousSession InspectPreviousHostLog(const std::filesystem::path &logs) {
  namespace fs = std::filesystem;
  PreviousSession result;
  std::error_code ec;
  const fs::path prev = logs / "host.log";
  if (!fs::is_regular_file(prev, ec))
    return result;
  const std::uintmax_t size = fs::file_size(prev, ec);
  if (ec || size == 0)
    return result;
  const auto prev_mtime = fs::last_write_time(prev, ec);

  std::ifstream in(prev, std::ios::binary);
  if (!in)
    return result;
  // Read up to the last 256 KiB (enough for the exit code line and last 40 lines).
  constexpr std::uintmax_t kTailMax = 256u * 1024u;
  if (size > kTailMax)
    in.seekg(static_cast<std::streamoff>(size - kTailMax), std::ios::beg);
  std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (content.find("host: exit code") != std::string::npos)
    return result;  // clean exit

  result.unexpected = true;
  // Split into lines and keep the last 40.
  std::vector<std::string> lines;
  std::size_t pos = 0;
  while (pos < content.size()) {
    std::size_t nl = content.find('\n', pos);
    std::string line = (nl == std::string::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    lines.push_back(std::move(line));
    if (nl == std::string::npos)
      break;
    pos = nl + 1;
  }
  // Drop a single trailing empty line caused by final '\n'.
  if (!lines.empty() && lines.back().empty())
    lines.pop_back();
  const std::size_t start = lines.size() > 40 ? lines.size() - 40 : 0;
  result.tail_lines.assign(lines.begin() + static_cast<std::ptrdiff_t>(start), lines.end());

  // Check if there is a crash-*.txt written around or after the previous session's log.
  try {
    fs::file_time_type newest_time{};
    std::string newest_name;
    for (const auto &item : fs::directory_iterator(logs, ec)) {
      if (!item.is_regular_file(ec))
        continue;
      const std::string name = PathToUtf8(item.path().filename());
      if (name.rfind("crash-", 0) != 0 || name.size() <= 10 ||
          name.compare(name.size() - 4, 4, ".txt") != 0)
        continue;
      const auto ct = item.last_write_time(ec);
      if (ct + std::chrono::seconds(10) < prev_mtime)
        continue;
      if (newest_name.empty() || ct > newest_time) {
        newest_time = ct;
        newest_name = name;
      }
    }
    result.crash_file = std::move(newest_name);
  } catch (...) {
    // Ignore directory iteration errors during startup inspection.
  }
  return result;
}

constexpr std::size_t kPendingLimit = 4u << 20;
constexpr std::size_t kRingLines = 60;
constexpr std::size_t kRingLineBytes = 256;

struct LineSlot {
  std::atomic<std::uint64_t> seq{0};  // even = stable, odd = writer active
  std::size_t len = 0;
  char data[kRingLineBytes]{};
};

struct LineRing {
  std::array<LineSlot, kRingLines> slots{};
  std::atomic<std::uint64_t> total{0};
  std::atomic<std::size_t> cur_len{0};
  char cur_data[kRingLineBytes]{};
  std::mutex write_mutex;

  void Append(std::string_view text) {
    const std::lock_guard lock(write_mutex);
    std::size_t cur = cur_len.load(std::memory_order_relaxed);
    for (char c : text) {
      if (c == '\r')
        continue;
      if (c == '\n') {
        CommitLocked(cur);
        cur = 0;
        continue;
      }
      if (cur < kRingLineBytes - 1) {
        cur_data[cur++] = c;
      }
    }
    cur_len.store(cur, std::memory_order_relaxed);
  }

  void CommitLocked(std::size_t len) {
    const std::uint64_t idx = total.load(std::memory_order_relaxed);
    LineSlot &slot = slots[idx % kRingLines];
    const std::uint64_t s = slot.seq.load(std::memory_order_relaxed);
    slot.seq.store(s | 1u, std::memory_order_release);
    if (len > 0)
      std::memcpy(slot.data, cur_data, len);
    slot.data[len] = '\0';
    slot.len = len;
    slot.seq.store((s | 1u) + 1u, std::memory_order_release);
    total.store(idx + 1u, std::memory_order_release);
  }

  // Lock-free reader safe for crash/signal handlers.
  std::size_t CopyTo(char *out, std::size_t out_size) const {
    if (!out || out_size == 0)
      return 0;
    const std::uint64_t end = total.load(std::memory_order_acquire);
    const std::uint64_t start = end > kRingLines ? end - kRingLines : 0;
    std::size_t pos = 0;
    for (std::uint64_t i = start; i < end && pos + 2 < out_size; ++i) {
      const LineSlot &slot = slots[i % kRingLines];
      const std::uint64_t s1 = slot.seq.load(std::memory_order_acquire);
      if (s1 & 1u)
        continue;  // writer active in this slot; skip instead of blocking
      const std::size_t len = slot.len < kRingLineBytes ? slot.len : kRingLineBytes - 1;
      const std::size_t copy_len = (pos + len + 1 < out_size) ? len : (out_size - pos - 2);
      if (copy_len > 0)
        std::memcpy(out + pos, slot.data, copy_len);
      const std::uint64_t s2 = slot.seq.load(std::memory_order_acquire);
      if (s1 != s2)
        continue;  // slot changed mid-copy
      pos += copy_len;
      out[pos++] = '\n';
    }
    out[pos] = '\0';
    return pos;
  }
};

std::string &CachedHomeDir() {
  static std::string *home = new std::string(DetectHomeDir());
  return *home;
}

} // namespace

struct HostLog::State {
  std::filesystem::path logs;
  std::string command_line;
  struct Stream {
    int fd = -1;
    int original = -1;
    bool redirected = false;
    std::thread pump;
    std::future<void> done;
  };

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
    if (fd == 2 && stream.original >= 0) {
      // Dedicated dup for crash reports so it remains valid even after Finish().
      crash_stderr_fd.store(OsDup(stream.original), std::memory_order_release);
    }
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
    // The thread writes to its own duplicate (see host_log.hpp).
    const int sink = stream.original >= 0 ? OsDup(stream.original) : -1;
    stream.pump = std::thread([this, sink, read_fd = fds[0], done = std::move(done)]() mutable {
      char buffer[4096];
      for (;;) {
        const long count = OsRead(read_fd, buffer, sizeof(buffer));
        if (count <= 0)
          break;
        for (long written = 0; sink >= 0 && written < count;) {
          const long part = OsWrite(sink, buffer + written, static_cast<unsigned>(count - written));
          if (part <= 0)
            break;
          written += part;
        }
        Record(std::string_view(buffer, static_cast<std::size_t>(count)));
      }
      OsClose(read_fd);
      if (sink >= 0)
        OsClose(sink);
      done.set_value();
    });
  }

  void Write(std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), file);
    std::fflush(file);
  }

  void Record(std::string_view text) {
    ring.Append(text);
    const std::lock_guard lock(mutex);
    if (file)
      Write(text);
    else if (pending.size() < kPendingLimit)
      pending.append(text);
  }

  Stream streams[2];
  std::atomic<int> crash_stderr_fd{-1};
  std::atomic<bool> finished{false};
  std::mutex mutex;
  std::FILE *file = nullptr;
  std::string name = "host.log";
  std::string pending;
  std::string exit_reason;
  LineRing ring;
  PreviousSession previous;
  bool previous_printed = false;
  bool is_secondary = false;
};

HostLog &HostLog::Get() {
  static HostLog *log = new HostLog;
  return *log;
}

HostLog::State &HostLog::S() {
  if (!m_state)
    m_state = new State;
  return *m_state;
}

const std::string &HostLog::FileName() const {
  static const std::string kDefault = "host.log";
  return m_state ? m_state->name : kDefault;
}

const std::filesystem::path &HostLog::LogsDir() const {
  static const std::filesystem::path kEmpty;
  return m_state ? m_state->logs : kEmpty;
}

int HostLog::OriginalStderrFd() const {
  if (!m_state)
    return 2;
  const int fd = m_state->crash_stderr_fd.load(std::memory_order_acquire);
  return fd >= 0 ? fd : 2;
}

std::size_t HostLog::CopyRecentLines(char *out, std::size_t out_size) const {
  if (!m_state)
    return 0;
  return m_state->ring.CopyTo(out, out_size);
}

std::string_view HostLog::HomeDir() { return CachedHomeDir(); }

std::string HostLog::RedactHome(std::string_view text) {
  return RedactHomeImpl(text, CachedHomeDir());
}

void HostLog::Start() {
  State &s = S();
  std::fflush(stdout);
  std::fflush(stderr);
  s.Redirect(s.streams[0], stdout, 1);
  s.Redirect(s.streams[1], stderr, 2);
  // A pipe would make stdout fully buffered, and scripts read the output live.
#if defined(_WIN32)
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
  std::setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);
#endif
  // Also for std::exit(), so that its last message isn't lost in the pipe.
  std::atexit([] { Get().Finish(std::nullopt); });
}

void HostLog::Open(const std::filesystem::path &logs, std::string_view command_line,
                   std::string_view custom_name) {
  State &s = S();
  try {
    std::error_code ec;
    std::filesystem::create_directories(logs, ec);
    const std::lock_guard lock(s.mutex);
    if (s.file)
      return;
    s.logs = logs;
    s.command_line = std::string(command_line);

    if (!custom_name.empty()) {
      // Dedicated log (e.g. shaders.log for --precompile-shaders): never rotate host.log
      // and never consume the previous session's unexpected-exit report.
      s.is_secondary = true;
      s.previous = PreviousSession{};
      s.name = std::string(custom_name);
      s.file = OpenUnshared(logs / s.name);
      if (!s.file) {
        const std::filesystem::path p(s.name);
        s.name = PathToUtf8(p.stem()) + "-" + std::to_string(ProcessId()) +
                 PathToUtf8(p.extension());
        s.file = OpenUnshared(logs / s.name);
      }
    } else if (IsFileHeldByOther(logs / "host.log")) {
      // A second game with the same user folder (a netplay test on one PC) gets its
      // own file instead of rotating or overwriting the first one's.
      s.is_secondary = true;
      s.name = "host-" + std::to_string(ProcessId()) + ".log";
      s.file = OpenUnshared(logs / s.name);
      PrunePidLogs(logs, s.name);
    } else {
      s.previous = InspectPreviousHostLog(logs);
      RotateHostLogs(logs);
      s.name = "host.log";
      s.file = OpenUnshared(logs / s.name);
      if (!s.file) {
        // Lost a race with another instance starting at the exact same moment.
        s.is_secondary = true;
        s.previous = PreviousSession{};
        s.name = "host-" + std::to_string(ProcessId()) + ".log";
        s.file = OpenUnshared(logs / s.name);
      }
      PrunePidLogs(logs, s.is_secondary ? s.name : std::string());
    }
    if (!s.file)
      return;
    s.Write("MP7NativeHost log, " + LocalTime("%Y-%m-%d %H:%M:%S") + "\ncommand line:" +
            RedactHome(command_line) + "\n\n");
    s.Write(s.pending);
    s.pending.clear();
  } catch (...) {
    // Logging setup must never crash or abort startup.
  }
}

void HostLog::PrintPreviousSessionReport() {
  State &s = S();
  PreviousSession prev;
  {
    const std::lock_guard lock(s.mutex);
    if (s.previous_printed || s.is_secondary || !s.previous.unexpected)
      return;
    s.previous_printed = true;
    prev = s.previous;
  }
  std::printf("[report] the previous session ended unexpectedly\n");
  if (!prev.crash_file.empty())
    std::printf("[report] crash file: %s\n", prev.crash_file.c_str());
  for (const std::string &line : prev.tail_lines)
    std::printf("| %s\n", RedactHome(line).c_str());
  std::fflush(stdout);
}

void HostLog::SetExitReason(std::string_view reason) {
  State &s = S();
  const std::lock_guard lock(s.mutex);
  s.exit_reason = std::string(reason);
}

std::string HostLog::WriteMissReport(std::string_view miss_line, std::string_view details) {
  State &s = S();
  if (s.logs.empty())
    return {};
  const std::string stem = "native-miss-" + LocalTime("%Y-%m-%d_%H%M%S");
  std::filesystem::path path = s.logs / (stem + ".txt");
  if (std::error_code ec; std::filesystem::exists(path, ec))
    path = s.logs / (stem + "-" + std::to_string(ProcessId()) + ".txt");
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out)
    return {};
  out << "The game reached code that isn't recompiled, so it was stopped (exit code 4).\n"
         "Please report this file. The whole output is in "
      << s.name << ".\n\n"
      << miss_line << "\n\n"
      << details << "\ncommand line:" << s.command_line << "\n";
  return path.filename().string();
}

void HostLog::Finish(std::optional<int> exit_code, std::string_view reason) {
  State &s = S();
  if (s.finished.exchange(true))
    return;
  if (exit_code) {
    std::string final_reason(reason);
    if (final_reason.empty()) {
      const std::lock_guard lock(s.mutex);
      final_reason = s.exit_reason;
    }
    if (final_reason.empty()) {
      final_reason = *exit_code == 0 ? "normal exit"
                                     : "error (exit code " + std::to_string(*exit_code) + ")";
    }
    if (*exit_code == 0)
      std::fprintf(stderr, "[report] exit: %s\n", final_reason.c_str());
    else
      std::fprintf(stderr, "[report] exit: %s (code %d)\n", final_reason.c_str(), *exit_code);
  }
  std::cout.flush();
  std::cerr.flush();
  std::fflush(stdout);
  std::fflush(stderr);
  for (State::Stream &stream : s.streams) {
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
  const std::lock_guard lock(s.mutex);
  if (!s.file)
    return;
  if (exit_code)
    s.Write("\nhost: exit code " + std::to_string(*exit_code) + "\n");
  std::fclose(s.file);
  s.file = nullptr;
}

} // namespace gp7
