// Host-side controller for MP7RecompPrepare --build-packs.
//
// Starts the pack builder on demand (or eagerly when the player enables
// "Play while compiling"), forwards disc-read prefetches and blocking
// EnsurePack requests over stdin, parses progress lines from stdout, and
// guarantees the child and its compilers end if the host process ends.
#pragma once

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>

namespace gp7 {

class PackManager {
public:
  enum class Mode { Background, Full };

  struct Progress {
    int done = 0;
    int total = 0;
    int eta_seconds = -1;
    std::string last_rel;
    std::string waiting_rel;  // non-empty while EnsurePack is blocking
    bool ready = false;
    int failed_count = 0;
    std::string last_failed_rel;
    std::string last_failed_reason;
    bool exited = false;
  };

  struct Options {
    std::filesystem::path prepare_exe;
    std::filesystem::path data_dir;
    std::filesystem::path pack_dir;  // e.g. <overlays_dir>/g<ID>_packs
    std::string lib_ext;             // ".dll", ".so", ".dylib"
    Mode initial_mode = Mode::Background;
    int max_jobs = 0;                // 0 = let MP7RecompPrepare decide
    std::function<void(const Progress &)> on_progress;
    // Called roughly every 16 ms on the thread blocked in EnsurePack (without holding
    // internal locks), so the host can keep pumping window events and drawing a waiting screen.
    std::function<void(const char *rel_name, double elapsed_seconds)> on_wait_tick;
    // Called once when EnsurePack finishes waiting.
    std::function<void(const char *rel_name, bool ok, bool cancelled)> on_wait_end;
  };

  explicit PackManager(Options options);
  ~PackManager();

  PackManager(const PackManager &) = delete;
  PackManager &operator=(const PackManager &) = delete;

  // Starts the background builder process if not already running.
  bool Start();
  // Stops any running or exited builder, clears failed packs, and starts fresh in `mode`.
  bool Restart(Mode mode);
  // Switches between background (low priority, 1/4 threads) and full speed.
  void SetMode(Mode mode);
  // Non-blocking: prioritizes rel_name if its pack is not yet on disk.
  void Prefetch(const char *rel_name);
  // Blocking: builds rel_name now with all allowed threads and returns true
  // once ready, or false if it cannot be built or was cancelled.
  bool EnsurePack(const char *rel_name);
  // Cancels an in-progress EnsurePack wait so it returns false promptly.
  void CancelWait();
  bool WasWaitCancelled() const;
  Progress GetProgress() const;
  void Stop();

private:
  bool StartLocked(const std::string &first_need = {});
  void ReapLocked();
  void SendLineLocked(const std::string &line);
  void ReaderLoop();
  void HandleLine(const std::string &line);
  static std::string LowerStem(const char *rel_name);

  Options m_options;
  mutable std::mutex m_mutex;
  std::condition_variable m_cv;
  Progress m_progress;
  std::unordered_set<std::string> m_built_packs;
  std::unordered_set<std::string> m_failed_packs;
  std::unordered_set<std::string> m_prefetched;
  bool m_started = false;
  bool m_exited = false;
  bool m_wait_cancelled = false;
  std::thread m_reader;

#if defined(_WIN32)
  void *m_job = nullptr;
  void *m_process = nullptr;
  void *m_stdin_write = nullptr;
  void *m_stdout_read = nullptr;
#else
  int m_pid = -1;
  int m_stdin_fd = -1;
  int m_stdout_fd = -1;
#endif
};

}  // namespace gp7
