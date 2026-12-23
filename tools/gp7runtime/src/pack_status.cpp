#include "pack_status.hpp"

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace gp7 {

namespace fs = std::filesystem;

std::filesystem::path ResolvePrepareExe(const std::filesystem::path &exe_dir) {
  std::error_code ec;
  if (const char *env = std::getenv("MP7_PREPARE_EXE"); env && *env) {
    fs::path p(env);
    if (fs::is_regular_file(p, ec))
      return p;
  }
#if defined(_WIN32)
  const fs::path candidate = exe_dir / "MP7RecompPrepare.exe";
#else
  const fs::path candidate = exe_dir / "MP7RecompPrepare";
#endif
  if (!exe_dir.empty() && fs::is_regular_file(candidate, ec))
    return candidate;
  return {};
}

PackStatus ParsePackStatusOutput(const std::string &output) {
  PackStatus st;
  bool got_ready = false;
  bool got_total = false;
  std::istringstream in(output);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    std::istringstream ls(line);
    std::string key;
    int val = 0;
    if (!(ls >> key >> val))
      continue;
    if (key == "ready") {
      st.ready = std::max(0, val);
      got_ready = true;
    } else if (key == "total") {
      st.total = std::max(0, val);
      got_total = true;
    } else if (key == "missing_boards") {
      st.missing_boards = std::max(0, val);
    } else if (key == "missing_minigames") {
      st.missing_minigames = std::max(0, val);
    } else if (key == "eta_full") {
      st.eta_full = val;
    } else if (key == "eta_background") {
      st.eta_background = val;
    } else if (key == "eta_median_minigame") {
      st.eta_median_minigame = val;
    } else if (key == "eta_largest_minigame") {
      st.eta_largest_minigame = val;
    }
  }
  st.valid = got_ready && got_total && st.total > 0;
  return st;
}

PackStatus QueryPackStatus(const std::filesystem::path &prepare_exe,
                           const std::filesystem::path &data_dir, int max_jobs) {
  std::error_code ec;
  if (prepare_exe.empty() || !fs::is_regular_file(prepare_exe, ec) || data_dir.empty())
    return {};

  const bool is_python = (prepare_exe.extension() == ".py");
  std::string output;

#if defined(_WIN32)
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE stdout_read = nullptr;
  HANDLE stdout_write = nullptr;
  if (!CreatePipe(&stdout_read, &stdout_write, &sa, 0))
    return {};
  SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0);

  std::wstring cmd;
  if (is_python)
    cmd = L"python -u \"" + prepare_exe.wstring() + L"\"";
  else
    cmd = L"\"" + prepare_exe.wstring() + L"\"";
  cmd += L" --data \"" + data_dir.wstring() + L"\" --pack-status";
  if (max_jobs > 0)
    cmd += L" --jobs " + std::to_wstring(max_jobs);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = stdout_write;
  si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

  PROCESS_INFORMATION pi{};
  const DWORD flags = CREATE_NO_WINDOW;
  const std::wstring work_dir = prepare_exe.parent_path().wstring();
  const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, flags, nullptr,
                                 work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi);
  CloseHandle(stdout_write);
  if (!ok) {
    CloseHandle(stdout_read);
    return {};
  }

  char buf[1024];
  DWORD n = 0;
  while (ReadFile(stdout_read, buf, sizeof(buf), &n, nullptr) && n > 0)
    output.append(buf, static_cast<std::size_t>(n));
  CloseHandle(stdout_read);

  WaitForSingleObject(pi.hProcess, 15000);
  DWORD exit_code = 1;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (exit_code != 0)
    return {};
#else
  int out_pipe[2]{-1, -1};
  if (pipe(out_pipe) != 0)
    return {};
  const pid_t pid = fork();
  if (pid < 0) {
    close(out_pipe[0]);
    close(out_pipe[1]);
    return {};
  }
  if (pid == 0) {
    dup2(out_pipe[1], STDOUT_FILENO);
    close(out_pipe[0]);
    close(out_pipe[1]);
    std::vector<std::string> args;
    if (is_python) {
      args.push_back("python3");
      args.push_back("-u");
    }
    args.push_back(prepare_exe.string());
    args.push_back("--data");
    args.push_back(data_dir.string());
    args.push_back("--pack-status");
    if (max_jobs > 0) {
      args.push_back("--jobs");
      args.push_back(std::to_string(max_jobs));
    }
    std::vector<char *> argv;
    for (std::string &a : args)
      argv.push_back(a.data());
    argv.push_back(nullptr);
    if (is_python)
      execvp(args[0].c_str(), argv.data());
    else
      execv(args[0].c_str(), argv.data());
    _exit(127);
  }
  close(out_pipe[1]);
  char buf[1024];
  ssize_t n = 0;
  while ((n = read(out_pipe[0], buf, sizeof(buf))) > 0)
    output.append(buf, static_cast<std::size_t>(n));
  close(out_pipe[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    return {};
#endif

  return ParsePackStatusOutput(output);
}

std::string FormatApproxTime(int seconds) {
  if (seconds < 0)
    return "not measured yet";
  if (seconds <= 1)
    return "about 1 second";
  if (seconds < 15)
    return "about " + std::to_string(seconds) + " seconds";
  if (seconds < 60) {
    const int rounded = ((seconds + 2) / 5) * 5;
    if (rounded >= 60)
      return "about 1 minute";
    return "about " + std::to_string(rounded) + " seconds";
  }
  if (seconds < 3600) {
    const int mins = std::max(1, (seconds + 30) / 60);
    if (mins >= 60)
      return "about 1 hour";
    return mins == 1 ? "about 1 minute" : ("about " + std::to_string(mins) + " minutes");
  }
  const int quarters = std::max(4, (seconds + 450) / 900);
  const int hours = quarters / 4;
  const int rem_mins = (quarters % 4) * 15;
  std::string out = "about " + std::to_string(hours) + (hours == 1 ? " hour" : " hours");
  if (rem_mins > 0)
    out += " " + std::to_string(rem_mins) + " minutes";
  return out;
}

}  // namespace gp7
