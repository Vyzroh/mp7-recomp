// Crash reporter: Windows SetUnhandledExceptionFilter (+ SIGABRT + minidump),
// POSIX sigaction on an alternate stack (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT),
// and std::set_terminate. Writes directly to the original stderr descriptor and to
// <logs>/crash-<local time>.txt (plus .dmp on Windows), keeping the 5 newest crash files.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

struct CPUState;

namespace gp7::crash {

struct Context {
  std::filesystem::path logs_dir;
  std::string version;
  int original_stderr_fd = -1;
  const CPUState *cpu = nullptr;  // optional raw pointer for guest pc/lr (read without locks)
};

// Allocates all buffers, loads dbghelp.dll (Windows), prunes old crash files to 5 newest,
// and installs crash/signal/terminate handlers.
void Install(const Context &ctx);

// Updates the raw pointer to CPUState after Core is created (or nullptr before destruction).
void SetCpuState(const CPUState *cpu);

// Updates the lock-free snapshot reported on crash.
void SetGuestTime(std::uint64_t cycles, std::uint64_t fields);
void SetScene(std::string_view scene);
void SetThreadRole(const char *role);

// Prunes crash-*.txt / crash-*.dmp files in `logs_dir`, keeping the `keep` newest.
void PruneCrashFiles(const std::filesystem::path &logs_dir, std::size_t keep = 5);

// Test helper for --test-crash <segv|abort|terminate|thread|stack>.
void TriggerTestCrash(std::string_view kind);

}  // namespace gp7::crash
