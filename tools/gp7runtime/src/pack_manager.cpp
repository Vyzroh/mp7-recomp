#include "pack_manager.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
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
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace gp7 {

namespace fs = std::filesystem;

std::string PackManager::LowerStem(const char *rel_name) {
  if (!rel_name || !*rel_name)
    return {};
  std::string stem = fs::path(rel_name).stem().string();
  for (char &c : stem)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return stem;
}

PackManager::PackManager(Options options) : m_options(std::move(options)) {
#if !defined(_WIN32)
  // Writing to a builder that has ended must not end the game.
  signal(SIGPIPE, SIG_IGN);
#endif
}

PackManager::~PackManager() { Stop(); }

bool PackManager::Start() {
  std::lock_guard lock(m_mutex);
  return StartLocked();
}

bool PackManager::Restart(Mode mode) {
  Stop();
  std::lock_guard lock(m_mutex);
  m_options.initial_mode = mode;
  m_failed_packs.clear();
  m_prefetched.clear();
  m_progress.ready = false;
  m_progress.failed_count = 0;
  m_progress.last_failed_rel.clear();
  m_progress.last_failed_reason.clear();
  m_progress.exited = false;
  m_progress.eta_seconds = -1;
  m_wait_cancelled = false;
  return StartLocked();
}

void PackManager::CancelWait() {
  {
    std::lock_guard lock(m_mutex);
    m_wait_cancelled = true;
  }
  m_cv.notify_all();
}

bool PackManager::WasWaitCancelled() const {
  std::lock_guard lock(m_mutex);
  return m_wait_cancelled;
}

bool PackManager::StartLocked(const std::string &first_need) {
  if (m_started && !m_exited)
    return true;
  if (m_started) {
    // It ends by itself when everything is built. A damaged pack can still need it again.
    if (!m_progress.ready)
      return false;
    ReapLocked();
    m_progress.ready = false;
  }
  std::error_code ec;
  if (m_options.prepare_exe.empty() || !fs::is_regular_file(m_options.prepare_exe, ec) ||
      m_options.data_dir.empty()) {
    m_exited = true;
    return false;
  }

  const bool is_python = (m_options.prepare_exe.extension() == ".py");

#if defined(_WIN32)
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE stdin_read = nullptr, stdin_write = nullptr;
  HANDLE stdout_read = nullptr, stdout_write = nullptr;
  if (!CreatePipe(&stdin_read, &stdin_write, &sa, 0) ||
      !CreatePipe(&stdout_read, &stdout_write, &sa, 0)) {
    if (stdin_read) CloseHandle(stdin_read);
    if (stdin_write) CloseHandle(stdin_write);
    if (stdout_read) CloseHandle(stdout_read);
    if (stdout_write) CloseHandle(stdout_write);
    m_exited = true;
    m_progress.exited = true;
    return false;
  }
  SetHandleInformation(stdin_write, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0);

  std::wstring cmd;
  if (is_python)
    cmd = L"python -u \"" + m_options.prepare_exe.wstring() + L"\"";
  else
    cmd = L"\"" + m_options.prepare_exe.wstring() + L"\"";
  cmd += L" --data \"" + m_options.data_dir.wstring() + L"\" --build-packs";
  if (m_options.initial_mode == Mode::Background)
    cmd += L" --background";
  if (!first_need.empty())
    cmd += L" --need " + fs::path(first_need).wstring();
  if (m_options.max_jobs > 0)
    cmd += L" --jobs " + std::to_wstring(m_options.max_jobs);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = stdin_read;
  si.hStdOutput = stdout_write;
  si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

  PROCESS_INFORMATION pi{};
  const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
  const std::wstring work_dir = m_options.prepare_exe.parent_path().wstring();
  const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, flags, nullptr,
                                 work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi);
  CloseHandle(stdin_read);
  CloseHandle(stdout_write);
  if (!ok) {
    CloseHandle(stdin_write);
    CloseHandle(stdout_read);
    m_exited = true;
    m_progress.exited = true;
    return false;
  }

  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
      AssignProcessToJobObject(job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);

  m_job = job;
  m_process = pi.hProcess;
  m_stdin_write = stdin_write;
  m_stdout_read = stdout_read;
#else
  int in_pipe[2]{-1, -1}, out_pipe[2]{-1, -1};
  if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) {
    if (in_pipe[0] >= 0) { close(in_pipe[0]); close(in_pipe[1]); }
    if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
    m_exited = true;
    m_progress.exited = true;
    return false;
  }
  const pid_t pid = fork();
  if (pid < 0) {
    close(in_pipe[0]); close(in_pipe[1]);
    close(out_pipe[0]); close(out_pipe[1]);
    m_exited = true;
    m_progress.exited = true;
    return false;
  }
  if (pid == 0) {
    setpgid(0, 0);
    signal(SIGPIPE, SIG_DFL);
    dup2(in_pipe[0], STDIN_FILENO);
    dup2(out_pipe[1], STDOUT_FILENO);
    close(in_pipe[0]); close(in_pipe[1]);
    close(out_pipe[0]); close(out_pipe[1]);
    std::vector<std::string> args;
    if (is_python) {
      args.push_back("python3");
      args.push_back("-u");
    }
    args.push_back(m_options.prepare_exe.string());
    args.push_back("--data");
    args.push_back(m_options.data_dir.string());
    args.push_back("--build-packs");
    if (m_options.initial_mode == Mode::Background)
      args.push_back("--background");
    if (!first_need.empty()) {
      args.push_back("--need");
      args.push_back(first_need);
    }
    if (m_options.max_jobs > 0) {
      args.push_back("--jobs");
      args.push_back(std::to_string(m_options.max_jobs));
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
  close(in_pipe[0]);
  close(out_pipe[1]);
  setpgid(pid, pid);
  m_pid = pid;
  m_stdin_fd = in_pipe[1];
  m_stdout_fd = out_pipe[0];
#endif

  m_started = true;
  m_exited = false;
  m_progress.exited = false;
  m_reader = std::thread(&PackManager::ReaderLoop, this);
  return true;
}

void PackManager::SendLineLocked(const std::string &line) {
  const std::string data = line + "\n";
#if defined(_WIN32)
  if (!m_stdin_write)
    return;
  DWORD written = 0;
  WriteFile(static_cast<HANDLE>(m_stdin_write), data.data(), static_cast<DWORD>(data.size()),
            &written, nullptr);
#else
  if (m_stdin_fd < 0)
    return;
  const ssize_t ignored = write(m_stdin_fd, data.data(), data.size());
  (void)ignored;
#endif
}

void PackManager::SetMode(Mode mode) {
  std::lock_guard lock(m_mutex);
  m_options.initial_mode = mode;
  if (m_started && !m_exited)
    SendLineLocked(mode == Mode::Background ? "background" : "full");
}

void PackManager::Prefetch(const char *rel_name) {
  const std::string key = LowerStem(rel_name);
  if (key.empty())
    return;
  {
    std::lock_guard lock(m_mutex);
    if (m_built_packs.contains(key) || m_failed_packs.contains(key) || m_prefetched.contains(key))
      return;
    std::error_code ec;
    if (!m_options.pack_dir.empty() &&
        fs::is_regular_file(m_options.pack_dir / (key + m_options.lib_ext), ec) &&
        fs::is_regular_file(m_options.pack_dir / (key + ".version"), ec)) {
      m_built_packs.insert(key);
      return;
    }
    m_prefetched.insert(key);
    if (!StartLocked())
      return;
    SendLineLocked(std::string("need ") + rel_name);
  }
}

bool PackManager::EnsurePack(const char *rel_name) {
  const std::string key = LowerStem(rel_name);
  if (key.empty())
    return false;
  std::function<void(const Progress &)> cb;
  std::function<void(const char *, double)> tick_cb;
  std::function<void(const char *, bool, bool)> end_cb;
  Progress snap;
  {
    std::unique_lock lock(m_mutex);
    if (m_wait_cancelled)
      return false;
    if (m_failed_packs.contains(key))
      return false;
    // The builder may have finished this pack, and ended, just now.
    if (m_started && m_exited && m_prefetched.contains(key) && m_built_packs.contains(key)) {
      m_prefetched.erase(key);
      return true;
    }
    m_built_packs.erase(key);  // the caller could not load it
    if (!StartLocked(rel_name)) {
      end_cb = m_options.on_wait_end;
      lock.unlock();
      if (end_cb)
        end_cb(rel_name, false, false);
      return false;
    }
    m_progress.waiting_rel = rel_name;
    cb = m_options.on_progress;
    tick_cb = m_options.on_wait_tick;
    end_cb = m_options.on_wait_end;
    snap = m_progress;
    SendLineLocked(std::string("need ") + rel_name);
  }
  if (cb)
    cb(snap);

  const auto start_time = std::chrono::steady_clock::now();
  bool ok = false;
  bool cancelled = false;
  {
    std::unique_lock lock(m_mutex);
    const auto done = [&] {
      return m_built_packs.contains(key) || m_failed_packs.contains(key) || m_progress.ready ||
             m_exited || m_wait_cancelled;
    };
    if (tick_cb) {
      while (!done()) {
        m_cv.wait_for(lock, std::chrono::milliseconds(16), done);
        if (done())
          break;
        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time).count();
        lock.unlock();
        tick_cb(rel_name, elapsed);
        lock.lock();
      }
    } else {
      m_cv.wait(lock, done);
    }
    cancelled = m_wait_cancelled;
    ok = !cancelled &&
         (m_built_packs.contains(key) || (m_progress.ready && !m_failed_packs.contains(key)));
    m_progress.waiting_rel.clear();
    snap = m_progress;
  }
  if (cb)
    cb(snap);
  if (end_cb)
    end_cb(rel_name, ok, cancelled);
  return ok;
}

PackManager::Progress PackManager::GetProgress() const {
  std::lock_guard lock(m_mutex);
  return m_progress;
}

void PackManager::HandleLine(const std::string &line) {
  std::istringstream in(line);
  std::string cmd;
  if (!(in >> cmd))
    return;
  std::function<void(const Progress &)> cb;
  Progress snap;
  {
    std::lock_guard lock(m_mutex);
    if (cmd == "pack") {
      int done = 0, total = 0;
      std::string rel;
      if (in >> done >> total >> rel) {
        m_progress.done = done;
        m_progress.total = total;
        m_progress.last_rel = rel;
        m_built_packs.insert(LowerStem(rel.c_str()));
        cb = m_options.on_progress;
        snap = m_progress;
      }
    } else if (cmd == "eta") {
      int sec = -1;
      if (in >> sec) {
        m_progress.eta_seconds = sec;
        cb = m_options.on_progress;
        snap = m_progress;
      }
    } else if (cmd == "pack-failed") {
      std::string rel, reason;
      in >> rel >> std::ws;
      std::getline(in, reason);
      if (!rel.empty()) {
        if (m_failed_packs.insert(LowerStem(rel.c_str())).second)
          ++m_progress.failed_count;
        m_progress.last_failed_rel = rel;
        m_progress.last_failed_reason = reason;
        cb = m_options.on_progress;
        snap = m_progress;
        std::fprintf(stderr, "[packs] failed to build %s: %s\n", rel.c_str(), reason.c_str());
      }
    } else if (cmd == "packs-ready") {
      m_progress.ready = true;
      m_progress.eta_seconds = 0;
      cb = m_options.on_progress;
      snap = m_progress;
    }
  }
  m_cv.notify_all();
  if (cb)
    cb(snap);
}

void PackManager::ReaderLoop() {
  std::string pending;
  char buf[1024];
  while (true) {
#if defined(_WIN32)
    DWORD n = 0;
    if (!ReadFile(static_cast<HANDLE>(m_stdout_read), buf, sizeof(buf), &n, nullptr) || n == 0)
      break;
#else
    const ssize_t n = read(m_stdout_fd, buf, sizeof(buf));
    if (n <= 0)
      break;
#endif
    pending.append(buf, static_cast<std::size_t>(n));
    std::size_t nl;
    while ((nl = pending.find('\n')) != std::string::npos) {
      std::string line = pending.substr(0, nl);
      pending.erase(0, nl + 1);
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      HandleLine(line);
    }
  }
  std::function<void(const Progress &)> cb;
  Progress snap;
  {
    std::lock_guard lock(m_mutex);
    m_exited = true;
    m_progress.exited = true;
    cb = m_options.on_progress;
    snap = m_progress;
  }
  m_cv.notify_all();
  if (cb)
    cb(snap);
}

void PackManager::Stop() {
  {
    std::lock_guard lock(m_mutex);
    if (!m_started)
      return;
    if (!m_exited)
      SendLineLocked("quit");
#if defined(_WIN32)
    if (m_stdin_write) {
      CloseHandle(static_cast<HANDLE>(m_stdin_write));
      m_stdin_write = nullptr;
    }
#else
    if (m_stdin_fd >= 0) {
      close(m_stdin_fd);
      m_stdin_fd = -1;
    }
#endif
  }

  // A running compiler can take many seconds, and a pack is only installed when it is complete,
  // so the builder can be ended at any time.
#if defined(_WIN32)
  if (m_process && WaitForSingleObject(static_cast<HANDLE>(m_process), 1500) == WAIT_TIMEOUT) {
    if (m_job)
      TerminateJobObject(static_cast<HANDLE>(m_job), 1);
    TerminateProcess(static_cast<HANDLE>(m_process), 1);
  }
#else
  if (m_pid > 0) {
    int status = 0;
    for (int i = 0; i < 30 && waitpid(m_pid, &status, WNOHANG) == 0; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    kill(-m_pid, SIGKILL);  // its own group: the builder and its compilers
  }
#endif
  std::lock_guard lock(m_mutex);
  ReapLocked();
}

// Frees what belongs to an ended builder. The reader thread takes the lock once more at its
// end, so m_mutex is released while it is joined.
void PackManager::ReapLocked() {
  m_mutex.unlock();
  if (m_reader.joinable())
    m_reader.join();
  m_mutex.lock();

#if defined(_WIN32)
  if (m_stdin_write) {
    CloseHandle(static_cast<HANDLE>(m_stdin_write));
    m_stdin_write = nullptr;
  }
  if (m_process) {
    CloseHandle(static_cast<HANDLE>(m_process));
    m_process = nullptr;
  }
  if (m_job) {
    CloseHandle(static_cast<HANDLE>(m_job));
    m_job = nullptr;
  }
  if (m_stdout_read) {
    CloseHandle(static_cast<HANDLE>(m_stdout_read));
    m_stdout_read = nullptr;
  }
#else
  if (m_stdin_fd >= 0) {
    close(m_stdin_fd);
    m_stdin_fd = -1;
  }
  if (m_stdout_fd >= 0) {
    close(m_stdout_fd);
    m_stdout_fd = -1;
  }
  if (m_pid > 0) {
    int status = 0;
    waitpid(m_pid, &status, 0);
    m_pid = -1;
  }
#endif
  m_started = false;
  m_exited = false;
}

}  // namespace gp7
