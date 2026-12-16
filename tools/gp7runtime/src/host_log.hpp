// {user}/Logs/host.log: a copy of everything the process writes to stdout and
// stderr, with the command line first and an exit-code line last. A small copy of
// the runner's RunnerLog (tools/mp7_run.cpp), including its fix: the copying
// threads write to their own duplicate of the original descriptor, because
// Finish() closes the original while a thread may still copy its last chunk.
#pragma once

#include <filesystem>
#include <optional>
#include <string_view>

namespace gp7 {

class HostLog {
public:
  // Never destroyed: the copying threads may still run when the process exits.
  static HostLog &Get();
  // Redirects stdout and stderr through pipes and starts copying them.
  void Start();
  // Opens <logs>/host.log (host-<pid>.log if another process has it) and writes
  // what was printed so far, after a header with the command line.
  void Open(const std::filesystem::path &logs, std::string_view command_line);
  // Ends the copying and restores the streams; with a code, adds "host: exit code N".
  // Also runs from std::atexit, without a code, if it wasn't called before.
  void Finish(std::optional<int> exit_code);

  const std::string &FileName() const;
  // Writes <logs>/native-miss-<local time>.txt (what exit code 4 asks the player to report)
  // with the miss line, the command line given to Open() and `details`. Needs Open().
  // Returns the file's name, empty if it couldn't be written.
  std::string WriteMissReport(std::string_view miss_line, std::string_view details);

private:
  HostLog() = default;
  struct State;
  State *m_state = nullptr;
  State &S();
};

} // namespace gp7
