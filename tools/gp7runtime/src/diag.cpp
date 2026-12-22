#include "diag.hpp"

#include <atomic>
#include <cstdio>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <powrprof.h>

#include <vector>
#elif defined(__linux__)
#include <fstream>
#include <sched.h>
#include <sys/sysinfo.h>
#include <thread>
#endif

namespace gp7::diag {
namespace {
std::atomic<bool> s_allow{false};
} // namespace

void SetAllowPowerThrottling(bool allow) { s_allow.store(allow, std::memory_order_relaxed); }
bool PowerThrottlingAllowed() { return s_allow.load(std::memory_order_relaxed); }

#ifdef _WIN32
namespace {

// Declared here so an older SDK still builds, and loaded by name so an older Windows
// still starts.
constexpr int kProcessPowerThrottling = 4;  // PROCESS_INFORMATION_CLASS::ProcessPowerThrottling
constexpr int kThreadPowerThrottling = 3;   // THREAD_INFORMATION_CLASS::ThreadPowerThrottling
constexpr ULONG kThrottlingVersion = 1;
constexpr ULONG kExecutionSpeed = 0x1;
constexpr ULONG kIgnoreTimerResolution = 0x4;

struct ThrottlingState {
  ULONG version;
  ULONG control_mask;
  ULONG state_mask;
};

using SetProcessInformationFn = BOOL(WINAPI *)(HANDLE, int, LPVOID, DWORD);
using SetThreadInformationFn = BOOL(WINAPI *)(HANDLE, int, LPVOID, DWORD);

template <typename Fn> Fn Kernel32(const char *name) {
  static const HMODULE module = GetModuleHandleW(L"kernel32.dll");
  return module ? reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(module, name))) : nullptr;
}

std::string Narrow(const wchar_t *text) {
  if (!text || !*text)
    return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (size <= 1)
    return {};
  std::string out(static_cast<std::size_t>(size - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
  return out;
}

std::string CpuName() {
  wchar_t buffer[256] = {};
  DWORD size = sizeof(buffer) - sizeof(wchar_t);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString",
                   RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS)
    return "unknown";
  std::string name = Narrow(buffer);
  const auto first = name.find_first_not_of(' ');  // the string is padded with spaces
  if (first == std::string::npos)
    return "unknown";
  return name.substr(first, name.find_last_not_of(' ') - first + 1);
}

unsigned PhysicalCores() {
  DWORD size = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size);
  if (size == 0)
    return 0;
  std::vector<unsigned char> buffer(size);
  if (!GetLogicalProcessorInformationEx(
          RelationProcessorCore, reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(buffer.data()), &size))
    return 0;
  unsigned cores = 0;
  for (DWORD offset = 0; offset < size;) {
    const auto *entry = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(buffer.data() + offset);
    offset += entry->Size;
    if (entry->Relationship == RelationProcessorCore)
      ++cores;
  }
  return cores;
}

std::string GuidText(const GUID &g) {
  char text[40];
  std::snprintf(text, sizeof(text), "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", g.Data1, g.Data2, g.Data3,
                g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
  return text;
}

std::string SchemeName(const GUID *scheme) {
  DWORD bytes = 0;
  PowerReadFriendlyName(nullptr, scheme, nullptr, nullptr, nullptr, &bytes);
  if (bytes == 0)
    return {};
  std::vector<UCHAR> buffer(bytes + sizeof(wchar_t));
  if (PowerReadFriendlyName(nullptr, scheme, nullptr, nullptr, buffer.data(), &bytes) != ERROR_SUCCESS)
    return {};
  return Narrow(reinterpret_cast<const wchar_t *>(buffer.data()));
}

// The Windows 11 "power mode" slider is an overlay scheme on top of the active scheme.
std::string PowerMode() {
  using Fn = DWORD(WINAPI *)(GUID *);
  static const HMODULE module = LoadLibraryW(L"powrprof.dll");
  const auto get = module ? reinterpret_cast<Fn>(reinterpret_cast<void *>(
                                GetProcAddress(module, "PowerGetEffectiveOverlayScheme")))
                          : nullptr;
  if (!get)
    return "not available";
  GUID overlay{};
  if (get(&overlay) != ERROR_SUCCESS)
    return "not available";
  struct Known {
    GUID guid;
    const char *name;
  };
  static const Known known[] = {
      {{0x961cc777, 0x2547, 0x4f9d, {0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a}}, "best power efficiency"},
      {{0x3af9b8d9, 0x7c97, 0x431d, {0xad, 0x78, 0x34, 0xa8, 0xbf, 0xea, 0x43, 0x9f}}, "better battery"},
      {{0x00000000, 0x0000, 0x0000, {0, 0, 0, 0, 0, 0, 0, 0}}, "balanced (no overlay)"},
      {{0x381b4222, 0xf694, 0x41f0, {0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e}}, "better performance"},
      {{0xded574b5, 0x45a0, 0x4f42, {0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38}}, "best performance"},
  };
  for (const Known &k : known)
    if (IsEqualGUID(k.guid, overlay))
      return k.name;
  return "unknown overlay " + GuidText(overlay);
}

std::string Percent(DWORD value) { return std::to_string(value) + "%"; }

void PrintMaxProcessorState(const GUID *scheme) {
  static const GUID sub_processor = {0x54533251, 0x82be, 0x4824, {0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00}};
  static const GUID throttle_max = {0xbc5038f7, 0x23e0, 0x4960, {0x96, 0xda, 0x33, 0xab, 0xaf, 0x59, 0x35, 0xec}};
  DWORD ac = 0, dc = 0;
  const bool have_ac = PowerReadACValueIndex(nullptr, scheme, &sub_processor, &throttle_max, &ac) == ERROR_SUCCESS;
  const bool have_dc = PowerReadDCValueIndex(nullptr, scheme, &sub_processor, &throttle_max, &dc) == ERROR_SUCCESS;
  std::printf("[diag] max processor state: AC %s, battery %s\n", have_ac ? Percent(ac).c_str() : "unknown",
              have_dc ? Percent(dc).c_str() : "unknown");
}

} // namespace

void PrintStartupDiagnostics() {
  const unsigned physical = PhysicalCores();
  const DWORD logical = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  DWORD_PTR process_mask = 0, system_mask = 0;
  const bool have_mask = GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask) != 0;
  std::printf("[diag] cpu: %s | %u physical cores, %lu logical CPUs\n", CpuName().c_str(), physical,
              static_cast<unsigned long>(logical));
  if (have_mask)
    std::printf("[diag] process affinity: 0x%llX of 0x%llX%s\n", static_cast<unsigned long long>(process_mask),
                static_cast<unsigned long long>(system_mask),
                process_mask == system_mask ? "" : " (restricted)");
  else
    std::printf("[diag] process affinity: unknown (several processor groups?)\n");

  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof(memory);
  if (GlobalMemoryStatusEx(&memory))
    std::printf("[diag] ram: %.1f GiB total, %.1f GiB free\n",
                static_cast<double>(memory.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0),
                static_cast<double>(memory.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0));

  SYSTEM_POWER_STATUS power{};
  if (GetSystemPowerStatus(&power)) {
    const char *line = power.ACLineStatus == 1 ? "AC" : power.ACLineStatus == 0 ? "battery" : "unknown";
    std::string battery = power.BatteryFlag == 128 ? "no battery" : "";
    if (battery.empty() && power.BatteryLifePercent != 255)
      battery = std::to_string(static_cast<int>(power.BatteryLifePercent)) + "% charge";
    if (battery.empty())
      battery = "charge unknown";
    std::printf("[diag] power: %s, %s, battery saver %s\n", line, battery.c_str(),
                (power.SystemStatusFlag & 1) ? "ON" : "off");
  } else {
    std::printf("[diag] power: GetSystemPowerStatus failed (error %lu)\n", GetLastError());
  }

  GUID *scheme = nullptr;
  if (PowerGetActiveScheme(nullptr, &scheme) == ERROR_SUCCESS && scheme) {
    const std::string name = SchemeName(scheme);
    std::printf("[diag] power scheme: %s (%s)\n", name.empty() ? "unnamed" : name.c_str(), GuidText(*scheme).c_str());
    std::printf("[diag] power mode (Windows 11 overlay): %s\n", PowerMode().c_str());
    PrintMaxProcessorState(scheme);
    LocalFree(scheme);
  } else {
    std::printf("[diag] power scheme: unknown\n");
  }
  std::fflush(stdout);
}

void DisableProcessPowerThrottling() {
  if (PowerThrottlingAllowed()) {
    std::printf("[diag] power throttling: left to Windows (--allow-power-throttling)\n");
    return;
  }
  const auto set = Kernel32<SetProcessInformationFn>("SetProcessInformation");
  if (!set) {
    std::printf("[diag] power throttling: SetProcessInformation not available on this Windows\n");
    return;
  }
  ThrottlingState state{kThrottlingVersion, kExecutionSpeed | kIgnoreTimerResolution, 0};
  if (set(GetCurrentProcess(), kProcessPowerThrottling, &state, sizeof(state)))
    std::printf("[diag] power throttling: process opted out (EcoQoS execution speed, timer resolution)\n");
  else
    std::printf("[diag] power throttling: opt-out failed (error %lu)\n", GetLastError());
}

void DisableThreadPowerThrottling(const char *thread_name) {
  if (PowerThrottlingAllowed())
    return;
  const auto set = Kernel32<SetThreadInformationFn>("SetThreadInformation");
  if (!set)
    return;
  ThrottlingState state{kThrottlingVersion, kExecutionSpeed, 0};
  if (set(GetCurrentThread(), kThreadPowerThrottling, &state, sizeof(state)))
    std::printf("[diag] power throttling: %s thread opted out\n", thread_name);
  else
    std::printf("[diag] power throttling: %s thread opt-out failed (error %lu)\n", thread_name, GetLastError());
}

#else  // not Windows: no power-throttling to opt out of

void PrintStartupDiagnostics() {
#if defined(__linux__)
  std::string cpu = "unknown";
  std::ifstream info("/proc/cpuinfo");
  for (std::string line; std::getline(info, line);) {
    if (line.rfind("model name", 0) != 0)
      continue;
    if (const auto colon = line.find(':'); colon != std::string::npos && colon + 2 <= line.size())
      cpu = line.substr(colon + 2);
    break;
  }
  cpu_set_t set;
  CPU_ZERO(&set);
  const int usable = sched_getaffinity(0, sizeof(set), &set) == 0 ? CPU_COUNT(&set) : 0;
  std::printf("[diag] cpu: %s | %u logical CPUs, %d usable by this process\n", cpu.c_str(),
              std::thread::hardware_concurrency(), usable);
  struct sysinfo memory {};
  if (sysinfo(&memory) == 0) {
    const double unit = static_cast<double>(memory.mem_unit) / (1024.0 * 1024.0 * 1024.0);
    std::printf("[diag] ram: %.1f GiB total, %.1f GiB free\n", memory.totalram * unit, memory.freeram * unit);
  }
#else
  std::printf("[diag] system diagnostics aren't available on this system yet\n");
#endif
  std::fflush(stdout);
}
void DisableProcessPowerThrottling() {}
void DisableThreadPowerThrottling(const char *) {}

#endif

} // namespace gp7::diag
