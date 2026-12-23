// {user}/Logs/host.log: a copy of everything the process writes to stdout and
// stderr, with the command line first and an exit-code line last. A small copy of
// the runner's RunnerLog (tools/mp7_run.cpp), including its fix: the copying
// threads write to their own duplicate of the original descriptor, because
// Finish() closes the original while a thread may still copy its last chunk.
#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace gp7 {

class HostLog {
public:
  // Never destroyed: the copying threads may still run when the process exits.
  static HostLog &Get();
  // Redirects stdout and stderr through pipes and starts copying them.
  void Start();
  // Opens <logs>/host.log (rotating previous host.log -> host-1.log..host-5.log, or
  // opening host-<pid>.log if another process holds host.log) and writes what was
  // printed so far, after a header with the command line.
  // When `custom_name` is non-empty (e.g. "shaders.log" for --precompile-shaders),
  // writes directly to <logs>/<custom_name> without rotating host.log or inspecting
  // the previous session.
  void Open(const std::filesystem::path &logs, std::string_view command_line,
            std::string_view custom_name = {});
  // Prints the previous session's unexpected-exit report (if any). Call after the
  // [report] header lines.
  void PrintPreviousSessionReport();
  // Sets a human-readable reason for the exit line (e.g. "window closed", "time limit").
  void SetExitReason(std::string_view reason);
  // Ends the copying and restores the streams; with a code, adds the exit reason line
  // and "host: exit code N". Also runs from std::atexit, without a code, if it wasn't
  // called before.
  void Finish(std::optional<int> exit_code, std::string_view reason = {});

  const std::string &FileName() const;
  const std::filesystem::path &LogsDir() const;
  // Returns the saved duplicate of the original stderr fd (bypasses the pipe/pump thread),
  // or -1 if stderr wasn't redirected. Safe to call from a crash handler.
  int OriginalStderrFd() const;
  // Copies the last up to 60 output lines from the preallocated ring buffer into `out`.
  // Lock-free and allocation-free: safe to call from a crash/signal handler.
  // Returns number of bytes written (not null-terminated unless room allows).
  std::size_t CopyRecentLines(char *out, std::size_t out_size) const;

  // Writes <logs>/native-miss-<local time>.txt (what exit code 4 asks the player to report)
  // with the miss line, the command line given to Open() and `details`. Needs Open().
  // Returns the file's name, empty if it couldn't be written.
  std::string WriteMissReport(std::string_view miss_line, std::string_view details);

  // Replaces occurrences of the user's home folder with "~" (both '/' and '\' separators).
  static std::string RedactHome(std::string_view text);
  // Returns the cached home folder path (set during Open/Start).
  static std::string_view HomeDir();

private:
  HostLog() = default;
  struct State;
  State *m_state = nullptr;
  State &S();
};

} // namespace gp7
