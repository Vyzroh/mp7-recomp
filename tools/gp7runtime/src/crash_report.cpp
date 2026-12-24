#include "crash_report.hpp"

#include "Core/PowerPC/StaticRecomp/StaticRecompABI.h"
#include "gp7runtime/machine.hpp"
#include "host_log.hpp"
#include "save_paths.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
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
#include <dbghelp.h>
#include <io.h>
#include <share.h>
#else
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#if defined(__APPLE__)
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif
#include <unistd.h>
#endif

namespace gp7::crash {
namespace {

constexpr std::size_t kReportBufSize = 32 * 1024;
constexpr std::size_t kRecentBufSize = 20 * 1024;
constexpr std::size_t kMaxFrames = 48;
constexpr std::size_t kPathBufSize = 1024;
constexpr std::size_t kSceneBufSize = 64;

// Static preallocated state (never allocates inside a crash handler).
std::atomic<bool> s_installed{false};
std::atomic<int> s_in_handler{0};
std::atomic<int> s_stderr_fd{2};
std::atomic<const CPUState *> s_cpu{nullptr};
std::atomic<std::uint64_t> s_guest_cycles{0};
std::atomic<std::uint64_t> s_guest_fields{0};
std::atomic<std::uint64_t> s_start_ms{0};
std::atomic<std::uint64_t> s_scene_seq{0};

char s_version[64] = "dev";
char s_logs_dir[kPathBufSize] = {};
char s_home_dir[512] = {};
char s_scene[kSceneBufSize] = "none";
char s_report_buf[kReportBufSize] = {};
char s_recent_buf[kRecentBufSize] = {};
char s_path_buf[kPathBufSize] = {};
#if defined(_WIN32)
wchar_t s_logs_wdir[kPathBufSize] = {};
wchar_t s_txt_wpath[kPathBufSize] = {};
wchar_t s_dmp_wpath[kPathBufSize] = {};

using MiniDumpWriteDumpFn = BOOL(WINAPI *)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                           PMINIDUMP_EXCEPTION_INFORMATION,
                                           PMINIDUMP_USER_STREAM_INFORMATION,
                                           PMINIDUMP_CALLBACK_INFORMATION);
HMODULE s_dbghelp = nullptr;
MiniDumpWriteDumpFn s_minidump_write = nullptr;
LPTOP_LEVEL_EXCEPTION_FILTER s_prev_filter = nullptr;
#else
alignas(16) char s_alt_stack[64 * 1024] = {};
#endif

thread_local const char *t_thread_role = "unknown";

std::uint64_t MonotonicMs() {
#if defined(_WIN32)
  return static_cast<std::uint64_t>(GetTickCount64());
#else
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1000ull +
         static_cast<std::uint64_t>(ts.tv_nsec) / 1000000ull;
#endif
}

struct Buf {
  char *data;
  std::size_t cap;
  std::size_t len = 0;

  void Ch(char c) {
    if (len + 1 < cap)
      data[len++] = c;
  }
  void Str(const char *s) {
    if (!s)
      return;
    while (*s && len + 1 < cap)
      data[len++] = *s++;
  }
  void Bytes(const char *s, std::size_t n) {
    if (!s)
      return;
    const std::size_t take = (len + n < cap) ? n : (cap - len - 1);
    if (take > 0) {
      std::memcpy(data + len, s, take);
      len += take;
    }
  }
  void U64(std::uint64_t v) {
    char tmp[32];
    int n = 0;
    do {
      tmp[n++] = static_cast<char>('0' + (v % 10));
      v /= 10;
    } while (v != 0 && n < 32);
    while (n > 0)
      Ch(tmp[--n]);
  }
  void Hex(std::uint64_t v, int min_digits = 0) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    char tmp[16];
    int n = 0;
    do {
      tmp[n++] = kHex[v & 0xF];
      v >>= 4;
    } while ((v != 0 || n < min_digits) && n < 16);
    while (n > 0)
      Ch(tmp[--n]);
  }
  void Fixed2(std::uint64_t whole_millis) {
    const std::uint64_t secs = whole_millis / 1000;
    const std::uint64_t centis = (whole_millis % 1000) / 10;
    U64(secs);
    Ch('.');
    Ch(static_cast<char>('0' + (centis / 10)));
    Ch(static_cast<char>('0' + (centis % 10)));
  }
  void Finish() {
    if (cap > 0)
      data[len < cap ? len : cap - 1] = '\0';
  }
};

void CopyCString(char *dst, std::size_t cap, std::string_view src) {
  if (cap == 0)
    return;
  const std::size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
  if (n > 0)
    std::memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

const char *BaseName(const char *path) {
  if (!path)
    return "unknown";
  const char *last = path;
  for (const char *p = path; *p; ++p) {
    if (*p == '/' || *p == '\\')
      last = p + 1;
  }
  return last;
}

bool HomeMatchChar(char a, char b) {
#if defined(_WIN32)
  if ((a == '/' || a == '\\') && (b == '/' || b == '\\'))
    return true;
  if (a >= 'A' && a <= 'Z')
    a = static_cast<char>(a - 'A' + 'a');
  if (b >= 'A' && b <= 'Z')
    b = static_cast<char>(b - 'A' + 'a');
#endif
  return a == b;
}

void AppendRedacted(Buf &b, const char *text, std::size_t text_len) {
  const std::size_t home_len = std::strlen(s_home_dir);
  if (home_len == 0 || text_len < home_len) {
    b.Bytes(text, text_len);
    return;
  }
  for (std::size_t i = 0; i < text_len;) {
    bool match = false;
    if (i + home_len <= text_len) {
      match = true;
      for (std::size_t j = 0; j < home_len; ++j) {
        if (!HomeMatchChar(text[i + j], s_home_dir[j])) {
          match = false;
          break;
        }
      }
      if (match && i + home_len < text_len) {
        const char next = text[i + home_len];
        if (next != '/' && next != '\\' && next != ' ' && next != '\t' && next != ')' &&
            next != ']' && next != '"' && next != '\'' && next != ',' && next != ';' &&
            next != ':' && next != '\r' && next != '\n')
          match = false;
      }
    }
    if (match) {
      b.Ch('~');
      i += home_len;
    } else {
      b.Ch(text[i++]);
    }
  }
}

void RawWriteAll(int fd, const char *data, std::size_t len) {
  if (fd < 0 || !data || len == 0)
    return;
  std::size_t written = 0;
  while (written < len) {
#if defined(_WIN32)
    const unsigned chunk =
        static_cast<unsigned>(len - written > 65536u ? 65536u : len - written);
    const int part = _write(fd, data + written, chunk);
#else
    const ssize_t part = write(fd, data + written, len - written);
#endif
    if (part <= 0)
      break;
    written += static_cast<std::size_t>(part);
  }
}

void FormatTimestamp(char *out, std::size_t cap) {
  // Use simple localtime; acceptable in a terminal crash handler (and we have a re-entrancy guard).
#if defined(_WIN32)
  SYSTEMTIME st{};
  GetLocalTime(&st);
  if (cap >= 20) {
    Buf b{out, cap};
    auto two = [&](unsigned v) {
      b.Ch(static_cast<char>('0' + (v / 10) % 10));
      b.Ch(static_cast<char>('0' + v % 10));
    };
    b.U64(st.wYear);
    b.Ch('-');
    two(st.wMonth);
    b.Ch('-');
    two(st.wDay);
    b.Ch('_');
    two(st.wHour);
    two(st.wMinute);
    two(st.wSecond);
    b.Finish();
  }
#else
  const time_t now = time(nullptr);
  struct tm parts {};
  localtime_r(&now, &parts);
  if (cap >= 20) {
    Buf b{out, cap};
    auto two = [&](int v) {
      b.Ch(static_cast<char>('0' + (v / 10) % 10));
      b.Ch(static_cast<char>('0' + v % 10));
    };
    b.U64(static_cast<std::uint64_t>(parts.tm_year + 1900));
    b.Ch('-');
    two(parts.tm_mon + 1);
    b.Ch('-');
    two(parts.tm_mday);
    b.Ch('_');
    two(parts.tm_hour);
    two(parts.tm_min);
    two(parts.tm_sec);
    b.Finish();
  }
#endif
}

void AppendModuleOffset(Buf &b, const void *addr) {
  if (!addr) {
    b.Str("0x0");
    return;
  }
#if defined(_WIN32)
  HMODULE mod = nullptr;
  char mod_path[MAX_PATH] = {};
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(addr), &mod) &&
      mod && GetModuleFileNameA(mod, mod_path, sizeof(mod_path)) > 0) {
    const std::uintptr_t offset =
        reinterpret_cast<std::uintptr_t>(addr) - reinterpret_cast<std::uintptr_t>(mod);
    b.Str(BaseName(mod_path));
    b.Str("+0x");
    b.Hex(offset);
    return;
  }
#else
  Dl_info info{};
  if (dladdr(addr, &info) && info.dli_fname && info.dli_fbase) {
    const std::uintptr_t offset =
        reinterpret_cast<std::uintptr_t>(addr) - reinterpret_cast<std::uintptr_t>(info.dli_fbase);
    b.Str(BaseName(info.dli_fname));
    b.Str("+0x");
    b.Hex(offset);
    if (info.dli_sname) {
      b.Str(" (");
      b.Str(info.dli_sname);
      b.Ch(')');
    }
    return;
  }
#endif
  b.Str("0x");
  b.Hex(reinterpret_cast<std::uintptr_t>(addr));
}

void SleepBriefMs(unsigned ms) {
#if defined(_WIN32)
  Sleep(ms);
#else
  struct timespec ts {};
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = static_cast<long>(ms % 1000) * 1000000L;
  nanosleep(&ts, nullptr);
#endif
}

void EnsureStackGuarantee() {
#if defined(_WIN32)
  ULONG guarantee = 64 * 1024;
  SetThreadStackGuarantee(&guarantee);
#endif
}

void AppendCommonHeader(Buf &b, const char *exception_name, const void *fault_addr,
                        const char *addr_label, const char *av_detail, const void *av_addr,
                        std::uint64_t thread_id, const char *crash_filename) {
  b.Str("[crash] Mario Party 7 Recompiled ");
  b.Str(s_version);
  b.Str(" crashed: ");
  b.Str(exception_name ? exception_name : "unknown");
  b.Str(addr_label ? addr_label : " at ");
  AppendModuleOffset(b, fault_addr);
  b.Ch('\n');

  if (av_detail && av_detail[0]) {
    b.Str("[crash] access violation: ");
    b.Str(av_detail);
    b.Str(" at 0x");
    b.Hex(reinterpret_cast<std::uintptr_t>(av_addr));
    b.Ch('\n');
  }

  b.Str("[crash] thread: ");
  b.U64(thread_id);
  b.Str(" (");
  b.Str(t_thread_role ? t_thread_role : "unknown");
  b.Str(")\n");

  const std::uint64_t uptime_ms = MonotonicMs() - s_start_ms.load(std::memory_order_relaxed);
  const std::uint64_t cycles = s_guest_cycles.load(std::memory_order_relaxed);
  const std::uint64_t fields = s_guest_fields.load(std::memory_order_relaxed);
  const std::uint64_t guest_ms = (cycles * 1000ull) / Machine::kCyclesPerSecond;

  b.Str("[crash] uptime: ");
  b.Fixed2(uptime_ms);
  b.Str(" s | guest time: ");
  b.Fixed2(guest_ms);
  b.Str(" s (");
  b.U64(fields);
  b.Str(" fields)\n");

  b.Str("[crash] scene: ");
  b.Str(s_scene[0] ? s_scene : "none");
  b.Ch('\n');

  if (const CPUState *cpu = s_cpu.load(std::memory_order_acquire)) {
    b.Str("[crash] guest pc: 0x");
    b.Hex(cpu->pc, 8);
    b.Str(" lr: 0x");
    b.Hex(cpu->lr, 8);
    b.Str(" msr: 0x");
    b.Hex(cpu->msr, 8);
    b.Ch('\n');
  }

  if (crash_filename && crash_filename[0]) {
    b.Str("[crash] report file: Logs/");
    b.Str(crash_filename);
    b.Ch('\n');
  }
}

void AppendBacktrace(Buf &b, void *const *frames, int count) {
  b.Str("[crash] backtrace:\n");
  if (count <= 0) {
    b.Str("[crash]   (unavailable)\n");
    return;
  }
  for (int i = 0; i < count; ++i) {
    b.Str("[crash]   #");
    b.U64(static_cast<std::uint64_t>(i));
    b.Ch(' ');
    AppendModuleOffset(b, frames[i]);
    b.Ch('\n');
  }
}

void AppendRecentLines(Buf &b) {
  const std::size_t n = HostLog::Get().CopyRecentLines(s_recent_buf, sizeof(s_recent_buf));
  if (n == 0)
    return;
  b.Str("[crash] last output lines:\n");
  std::size_t pos = 0;
  while (pos < n) {
    std::size_t nl = pos;
    while (nl < n && s_recent_buf[nl] != '\n')
      ++nl;
    b.Str("[crash] | ");
    AppendRedacted(b, s_recent_buf + pos, nl - pos);
    b.Ch('\n');
    pos = nl + 1;
  }
}

void BuildCrashPaths(const char *timestamp, char *txt_name_out, std::size_t txt_name_cap) {
  Buf name{txt_name_out, txt_name_cap};
  name.Str("crash-");
  name.Str(timestamp);
  name.Str(".txt");
  name.Finish();

#if defined(_WIN32)
  const std::size_t dir_len = std::wcslen(s_logs_wdir);
  if (dir_len > 0 && dir_len + 64 < kPathBufSize) {
    std::wcscpy(s_txt_wpath, s_logs_wdir);
    if (s_txt_wpath[dir_len - 1] != L'\\' && s_txt_wpath[dir_len - 1] != L'/') {
      s_txt_wpath[dir_len] = L'\\';
      s_txt_wpath[dir_len + 1] = L'\0';
    }
    const std::size_t base_len = std::wcslen(s_txt_wpath);
    std::size_t k = 0;
    while (txt_name_out[k] && base_len + k + 1 < kPathBufSize) {
      s_txt_wpath[base_len + k] = static_cast<wchar_t>(txt_name_out[k]);
      ++k;
    }
    s_txt_wpath[base_len + k] = L'\0';

    std::wcscpy(s_dmp_wpath, s_txt_wpath);
    if (base_len + k >= 4) {
      s_dmp_wpath[base_len + k - 3] = L'd';
      s_dmp_wpath[base_len + k - 2] = L'm';
      s_dmp_wpath[base_len + k - 1] = L'p';
    }
  } else {
    s_txt_wpath[0] = L'\0';
    s_dmp_wpath[0] = L'\0';
  }
#else
  Buf path{s_path_buf, sizeof(s_path_buf)};
  if (s_logs_dir[0]) {
    path.Str(s_logs_dir);
    const std::size_t dlen = std::strlen(s_logs_dir);
    if (dlen > 0 && s_logs_dir[dlen - 1] != '/')
      path.Ch('/');
    path.Str(txt_name_out);
  }
  path.Finish();
#endif
}

void WriteCrashTextFile(const char *data, std::size_t len) {
#if defined(_WIN32)
  if (!s_txt_wpath[0])
    return;
  HANDLE h = CreateFileW(s_txt_wpath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE)
    return;
  std::size_t written = 0;
  while (written < len) {
    DWORD chunk = static_cast<DWORD>(len - written > 65536u ? 65536u : len - written);
    DWORD did = 0;
    if (!WriteFile(h, data + written, chunk, &did, nullptr) || did == 0)
      break;
    written += did;
  }
  CloseHandle(h);
#else
  if (!s_path_buf[0])
    return;
  const int fd = open(s_path_buf, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0)
    return;
  RawWriteAll(fd, data, len);
  close(fd);
#endif
}

void EmitCrashReport(const char *exception_name, const void *fault_addr,
                     const char *addr_label, const char *av_detail, const void *av_addr,
                     std::uint64_t thread_id, void *const *frames, int frame_count,
                     int exit_code
#if defined(_WIN32)
                     ,
                     EXCEPTION_POINTERS *exc_ptrs
#endif
) {
  if (s_in_handler.exchange(1, std::memory_order_acq_rel) != 0) {
    // Re-entrant crash inside the handler itself: stop immediately.
#if defined(_WIN32)
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exit_code ? exit_code : 139));
#else
    _exit(exit_code ? exit_code : 139);
#endif
    return;
  }

  // Give the HostLog copying thread a brief chance to drain the pipe into the ring buffer.
  SleepBriefMs(100);

  char timestamp[32] = {};
  FormatTimestamp(timestamp, sizeof(timestamp));
  char txt_name[64] = {};
  BuildCrashPaths(timestamp, txt_name, sizeof(txt_name));

  Buf b{s_report_buf, sizeof(s_report_buf)};
  AppendCommonHeader(b, exception_name, fault_addr, addr_label, av_detail, av_addr, thread_id,
#if defined(_WIN32)
                     s_txt_wpath[0] ? txt_name : nullptr
#else
                     s_path_buf[0] ? txt_name : nullptr
#endif
  );
  AppendBacktrace(b, frames, frame_count);

#if defined(_WIN32)
  if (s_minidump_write && s_dmp_wpath[0]) {
    HANDLE dmp = CreateFileW(s_dmp_wpath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dmp != INVALID_HANDLE_VALUE) {
      MINIDUMP_EXCEPTION_INFORMATION mei{};
      mei.ThreadId = static_cast<DWORD>(thread_id);
      mei.ExceptionPointers = exc_ptrs;
      mei.ClientPointers = FALSE;
      const BOOL ok = s_minidump_write(GetCurrentProcess(), GetCurrentProcessId(), dmp,
                                       MiniDumpNormal, exc_ptrs ? &mei : nullptr, nullptr, nullptr);
      CloseHandle(dmp);
      if (ok) {
        b.Str("[crash] minidump: Logs/crash-");
        b.Str(timestamp);
        b.Str(".dmp\n");
      }
    }
  }
#endif

  AppendRecentLines(b);
  b.Finish();

  // Write the crash text file BEFORE original stderr, in case the stderr pipe is blocked.
  WriteCrashTextFile(b.data, b.len);
  const int fd = s_stderr_fd.load(std::memory_order_acquire);
  RawWriteAll(fd, b.data, b.len);
}

#if defined(_WIN32)
const char *ExceptionName(DWORD code) {
  switch (code) {
  case EXCEPTION_ACCESS_VIOLATION:
    return "EXCEPTION_ACCESS_VIOLATION";
  case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
  case EXCEPTION_BREAKPOINT:
    return "EXCEPTION_BREAKPOINT";
  case EXCEPTION_DATATYPE_MISALIGNMENT:
    return "EXCEPTION_DATATYPE_MISALIGNMENT";
  case EXCEPTION_FLT_DENORMAL_OPERAND:
    return "EXCEPTION_FLT_DENORMAL_OPERAND";
  case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
  case EXCEPTION_FLT_INEXACT_RESULT:
    return "EXCEPTION_FLT_INEXACT_RESULT";
  case EXCEPTION_FLT_INVALID_OPERATION:
    return "EXCEPTION_FLT_INVALID_OPERATION";
  case EXCEPTION_FLT_OVERFLOW:
    return "EXCEPTION_FLT_OVERFLOW";
  case EXCEPTION_FLT_STACK_CHECK:
    return "EXCEPTION_FLT_STACK_CHECK";
  case EXCEPTION_FLT_UNDERFLOW:
    return "EXCEPTION_FLT_UNDERFLOW";
  case EXCEPTION_ILLEGAL_INSTRUCTION:
    return "EXCEPTION_ILLEGAL_INSTRUCTION";
  case EXCEPTION_IN_PAGE_ERROR:
    return "EXCEPTION_IN_PAGE_ERROR";
  case EXCEPTION_INT_DIVIDE_BY_ZERO:
    return "EXCEPTION_INT_DIVIDE_BY_ZERO";
  case EXCEPTION_INT_OVERFLOW:
    return "EXCEPTION_INT_OVERFLOW";
  case EXCEPTION_INVALID_DISPOSITION:
    return "EXCEPTION_INVALID_DISPOSITION";
  case EXCEPTION_NONCONTINUABLE_EXCEPTION:
    return "EXCEPTION_NONCONTINUABLE_EXCEPTION";
  case EXCEPTION_PRIV_INSTRUCTION:
    return "EXCEPTION_PRIV_INSTRUCTION";
  case EXCEPTION_SINGLE_STEP:
    return "EXCEPTION_SINGLE_STEP";
  case EXCEPTION_STACK_OVERFLOW:
    return "EXCEPTION_STACK_OVERFLOW";
  default:
    return "WIN32_EXCEPTION";
  }
}

LONG WINAPI SehHandler(EXCEPTION_POINTERS *ptrs) {
  const DWORD code = (ptrs && ptrs->ExceptionRecord) ? ptrs->ExceptionRecord->ExceptionCode : 0;
  const void *addr =
      (ptrs && ptrs->ExceptionRecord) ? ptrs->ExceptionRecord->ExceptionAddress : nullptr;
  const char *av_detail = nullptr;
  const void *av_addr = nullptr;
  if (code == EXCEPTION_ACCESS_VIOLATION && ptrs && ptrs->ExceptionRecord &&
      ptrs->ExceptionRecord->NumberParameters >= 2) {
    const ULONG_PTR kind = ptrs->ExceptionRecord->ExceptionInformation[0];
    av_detail = kind == 0 ? "read" : kind == 1 ? "write" : kind == 8 ? "DEP execute" : "unknown";
    av_addr = reinterpret_cast<const void *>(ptrs->ExceptionRecord->ExceptionInformation[1]);
  }
  void *frames[kMaxFrames] = {};
  const USHORT count = RtlCaptureStackBackTrace(0, static_cast<DWORD>(kMaxFrames), frames, nullptr);
  EmitCrashReport(ExceptionName(code), addr, " at ", av_detail, av_addr, GetCurrentThreadId(),
                  frames, count, static_cast<int>(code ? code : 139), ptrs);
  TerminateProcess(GetCurrentProcess(), code ? code : 139u);
  return EXCEPTION_EXECUTE_HANDLER;
}

void AbortHandler(int sig) {
  (void)sig;
  void *frames[kMaxFrames] = {};
  const USHORT count = RtlCaptureStackBackTrace(0, static_cast<DWORD>(kMaxFrames), frames, nullptr);
  EmitCrashReport("SIGABRT", count > 0 ? frames[0] : nullptr, " at ", nullptr, nullptr,
                  GetCurrentThreadId(), frames, count, 134, nullptr);
  TerminateProcess(GetCurrentProcess(), 134u);
}
#else
const char *SignalName(int sig) {
  switch (sig) {
  case SIGSEGV:
    return "SIGSEGV";
  case SIGBUS:
    return "SIGBUS";
  case SIGILL:
    return "SIGILL";
  case SIGFPE:
    return "SIGFPE";
  case SIGABRT:
    return "SIGABRT";
  default:
    return "SIGNAL";
  }
}

const void *FaultPcFromContext(void *ucontext_ptr) {
  if (!ucontext_ptr)
    return nullptr;
  auto *uc = static_cast<ucontext_t *>(ucontext_ptr);
#if defined(__linux__) && defined(__x86_64__)
  return reinterpret_cast<const void *>(uc->uc_mcontext.gregs[REG_RIP]);
#elif defined(__linux__) && defined(__aarch64__)
  return reinterpret_cast<const void *>(uc->uc_mcontext.pc);
#elif defined(__APPLE__) && defined(__x86_64__)
  return reinterpret_cast<const void *>(uc->uc_mcontext->__ss.__rip);
#elif defined(__APPLE__) && defined(__aarch64__)
  return reinterpret_cast<const void *>(uc->uc_mcontext->__ss.__pc);
#else
  (void)uc;
  return nullptr;
#endif
}

std::uint64_t CurrentPosixThreadId() {
#if defined(__APPLE__)
  return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(pthread_self()));
#else
  return static_cast<std::uint64_t>(pthread_self());
#endif
}

void PosixSignalHandler(int sig, siginfo_t *info, void *ucontext_ptr) {
  void *frames[kMaxFrames] = {};
  const int count = backtrace(frames, static_cast<int>(kMaxFrames));
  const void *pc = FaultPcFromContext(ucontext_ptr);
  const bool has_addr =
      info && (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE);
  const void *fault_addr = pc ? pc : (count > 0 ? frames[0] : nullptr);
  const void *data_addr = has_addr ? info->si_addr : nullptr;
  EmitCrashReport(SignalName(sig), fault_addr, " at ", has_addr ? "address" : nullptr, data_addr,
                  CurrentPosixThreadId(), frames, count, 128 + sig);
  _exit(128 + sig);
}
#endif

void TerminateHandler() {
  void *frames[kMaxFrames] = {};
#if defined(_WIN32)
  const int count = RtlCaptureStackBackTrace(0, static_cast<DWORD>(kMaxFrames), frames, nullptr);
  const std::uint64_t tid = GetCurrentThreadId();
#else
  const int count = backtrace(frames, static_cast<int>(kMaxFrames));
  const std::uint64_t tid = CurrentPosixThreadId();
#endif
  EmitCrashReport("std::terminate", count > 0 ? frames[0] : nullptr, " at ", nullptr, nullptr,
                  tid, frames, count, 134
#if defined(_WIN32)
                  ,
                  nullptr
#endif
  );
#if defined(_WIN32)
  TerminateProcess(GetCurrentProcess(), 134u);
#else
  _exit(134);
#endif
}

bool IsCrashFileName(const std::string &name) {
  if (name.rfind("crash-", 0) != 0)
    return false;
  return (name.size() > 10 && name.compare(name.size() - 4, 4, ".txt") == 0) ||
         (name.size() > 10 && name.compare(name.size() - 4, 4, ".dmp") == 0);
}

}  // namespace

void PruneCrashFiles(const std::filesystem::path &logs_dir, std::size_t keep) {
  namespace fs = std::filesystem;
  if (logs_dir.empty())
    return;
  try {
    std::error_code ec;
    struct StemEntry {
      std::string stem;
      fs::file_time_type mtime;
      std::vector<fs::path> files;
    };
    std::vector<StemEntry> groups;
    for (const auto &item : fs::directory_iterator(logs_dir, ec)) {
      if (!item.is_regular_file(ec))
        continue;
      const std::string name = PathToUtf8(item.path().filename());
      if (!IsCrashFileName(name))
        continue;
      const std::string stem = name.substr(0, name.size() - 4);
      const auto mt = item.last_write_time(ec);
      auto it = std::find_if(groups.begin(), groups.end(),
                             [&](const StemEntry &g) { return g.stem == stem; });
      if (it == groups.end()) {
        groups.push_back({stem, mt, {item.path()}});
      } else {
        if (mt > it->mtime)
          it->mtime = mt;
        it->files.push_back(item.path());
      }
    }
    if (groups.size() <= keep)
      return;
    std::sort(groups.begin(), groups.end(), [](const StemEntry &a, const StemEntry &b) {
      return a.mtime > b.mtime;
    });
    for (std::size_t i = keep; i < groups.size(); ++i) {
      for (const fs::path &p : groups[i].files)
        fs::remove(p, ec);
    }
  } catch (...) {
    // Never let crash-file pruning fail startup.
  }
}

void Install(const Context &ctx) {
  if (s_installed.exchange(true))
    return;
  s_start_ms.store(MonotonicMs(), std::memory_order_relaxed);
  s_stderr_fd.store(ctx.original_stderr_fd >= 0 ? ctx.original_stderr_fd : 2,
                    std::memory_order_release);
  s_cpu.store(ctx.cpu, std::memory_order_release);
  CopyCString(s_version, sizeof(s_version), ctx.version.empty() ? "dev" : ctx.version);
  CopyCString(s_home_dir, sizeof(s_home_dir), HostLog::HomeDir());
  t_thread_role = "main";

  if (!ctx.logs_dir.empty()) {
    try {
      std::error_code ec;
      std::filesystem::create_directories(ctx.logs_dir, ec);
      PruneCrashFiles(ctx.logs_dir, 5);
      const std::string dir_str = PathToUtf8(ctx.logs_dir);
      CopyCString(s_logs_dir, sizeof(s_logs_dir), dir_str);
#if defined(_WIN32)
      const std::wstring wdir = ctx.logs_dir.wstring();
      const std::size_t n = wdir.size() < kPathBufSize - 1 ? wdir.size() : kPathBufSize - 1;
      std::memcpy(s_logs_wdir, wdir.data(), n * sizeof(wchar_t));
      s_logs_wdir[n] = L'\0';
#endif
    } catch (...) {
      // Never let crash-report path setup fail startup.
    }
  }

#if defined(_WIN32)
  // Load dbghelp.dll at startup so the crash handler never calls LoadLibrary.
  s_dbghelp = LoadLibraryW(L"dbghelp.dll");
  if (s_dbghelp) {
    s_minidump_write = reinterpret_cast<MiniDumpWriteDumpFn>(
        reinterpret_cast<void *>(GetProcAddress(s_dbghelp, "MiniDumpWriteDump")));
  }
  EnsureStackGuarantee();
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  s_prev_filter = SetUnhandledExceptionFilter(SehHandler);
  std::signal(SIGABRT, AbortHandler);
#else
  // Warm up backtrace() so its first call allocates outside a signal handler.
  {
    void *warm[4] = {};
    (void)backtrace(warm, 4);
  }
  stack_t ss{};
  ss.ss_sp = s_alt_stack;
  ss.ss_size = sizeof(s_alt_stack);
  ss.ss_flags = 0;
  sigaltstack(&ss, nullptr);

  struct sigaction sa {};
  sa.sa_sigaction = PosixSignalHandler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
    sigaction(sig, &sa, nullptr);
#endif

  std::set_terminate(TerminateHandler);
}

void SetCpuState(const CPUState *cpu) { s_cpu.store(cpu, std::memory_order_release); }

void SetGuestTime(std::uint64_t cycles, std::uint64_t fields) {
  s_guest_cycles.store(cycles, std::memory_order_relaxed);
  s_guest_fields.store(fields, std::memory_order_relaxed);
}

void SetScene(std::string_view scene) {
  const std::uint64_t seq = s_scene_seq.load(std::memory_order_relaxed);
  s_scene_seq.store(seq | 1u, std::memory_order_release);
  CopyCString(s_scene, sizeof(s_scene), scene.empty() ? "none" : scene);
  s_scene_seq.store((seq | 1u) + 1u, std::memory_order_release);
}

void SetThreadRole(const char *role) {
  t_thread_role = role ? role : "unknown";
  if (role && std::strcmp(role, "guest") == 0)
    EnsureStackGuarantee();
}

static volatile int s_stack_sink = 0;
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
static int CauseStackOverflow(int depth) {
  volatile char pad[4096];
  pad[0] = static_cast<char>(depth);
  const int r = CauseStackOverflow(depth + 1);
  s_stack_sink += pad[0] + r;
  return s_stack_sink;
}

void TriggerTestCrash(std::string_view kind) {
  if (kind == "segv") {
    volatile int *p = nullptr;
    *p = 42;
  } else if (kind == "abort") {
    std::abort();
  } else if (kind == "terminate") {
    std::terminate();
  } else if (kind == "thread") {
    std::thread([] {
      SetThreadRole("test-worker");
      volatile int *p = nullptr;
      *p = 42;
    }).join();
  } else if (kind == "stack") {
    (void)CauseStackOverflow(0);
  }
}

}  // namespace gp7::crash
