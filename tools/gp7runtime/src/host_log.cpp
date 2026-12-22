#include "host_log.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <future>
#include <iostream>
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

constexpr std::size_t kPendingLimit = 4u << 20;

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
    const std::lock_guard lock(mutex);
    if (file)
      Write(text);
    else if (pending.size() < kPendingLimit)
      pending.append(text);
  }

  Stream streams[2];
  std::atomic<bool> finished{false};
  std::mutex mutex;
  std::FILE *file = nullptr;
  std::string name = "host.log";
  std::string pending;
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

const std::string &HostLog::FileName() const { return m_state->name; }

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

void HostLog::Open(const std::filesystem::path &logs, std::string_view command_line) {
  State &s = S();
  std::error_code ec;
  std::filesystem::create_directories(logs, ec);
  const std::lock_guard lock(s.mutex);
  if (s.file)
    return;
  s.logs = logs;
  s.command_line = std::string(command_line);
  // A second game with the same user folder (a netplay test on one PC) gets its
  // own file instead of overwriting the first one's.
  s.name = "host.log";
  s.file = OpenUnshared(logs / s.name);
  if (!s.file) {
    s.name = "host-" + std::to_string(ProcessId()) + ".log";
    s.file = OpenUnshared(logs / s.name);
  }
  if (!s.file)
    return;
  s.Write("MP7NativeHost log, " + LocalTime("%Y-%m-%d %H:%M:%S") + "\ncommand line:" +
          std::string(command_line) + "\n\n");
  s.Write(s.pending);
  s.pending.clear();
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

void HostLog::Finish(std::optional<int> exit_code) {
  State &s = S();
  if (s.finished.exchange(true))
    return;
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
