#include "sampler.hpp"

#if defined(_WIN32)
#include <windows.h>
#include <dbghelp.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "winmm.lib")

namespace gp7 {
namespace {

constexpr int kFrames = 6;  // RIP and five callers

struct Sample {
  DWORD64 frame[kFrames];
  std::uint32_t guest_pc;
};

class WinSampler final : public Sampler {
public:
  WinSampler(std::string path, HANDLE thread, const volatile std::uint32_t *guest_pc)
      : m_path(std::move(path)), m_thread(thread), m_guest_pc(guest_pc) {
    m_samples.reserve(8 << 20);  // no allocation while the guest thread is stopped
    timeBeginPeriod(1);
    m_worker = std::thread([this] { Loop(); });
  }

  ~WinSampler() override {
    m_stop = true;
    m_worker.join();
    timeEndPeriod(1);
    Write();
    CloseHandle(m_thread);
  }

private:
  void Loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (!m_stop) {
      Sleep(1);
      if (m_samples.size() == m_samples.capacity())
        continue;
      if (SuspendThread(m_thread) == static_cast<DWORD>(-1))
        continue;
      CONTEXT context{};
      context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
      if (GetThreadContext(m_thread, &context)) {
        Sample s{{context.Rip}, *m_guest_pc};
        // Up the stack; a leaf function has no unwind entry and its return
        // address is at [rsp].
        for (int level = 1; level < kFrames; ++level) {
          DWORD64 image = 0;
          PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &image, nullptr);
          if (entry) {
            void *handler_data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, entry, &context, &handler_data,
                             &frame, nullptr);
          } else {
            context.Rip = *reinterpret_cast<DWORD64 *>(context.Rsp);
            context.Rsp += 8;
          }
          s.frame[level] = context.Rip;
          if (!context.Rip)
            break;
        }
        m_samples.push_back(s);
      }
      ResumeThread(m_thread);
    }
  }

  struct Name {
    std::string module, function;
  };

  Name Resolve(HANDLE process, DWORD64 address) {
    auto found = m_names.find(address);
    if (found != m_names.end())
      return found->second;
    Name name{"?", "?"};
    IMAGEHLP_MODULE64 module{};
    module.SizeOfStruct = sizeof(module);
    if (SymGetModuleInfo64(process, address, &module))
      name.module = module.ModuleName;
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512];
    auto *symbol = reinterpret_cast<SYMBOL_INFO *>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 511;
    DWORD64 displacement = 0;
    if (SymFromAddr(process, address, &displacement, symbol)) {
      name.function = symbol->Name;
      // Exports only (a DLL without a PDB): far from the export means "somewhere".
      if (module.SymType == SymExport && displacement > 0x10000)
        name.function = "(no symbol)";
    } else {
      name.function = "(no symbol)";
    }
    m_names.emplace(address, name);
    return name;
  }

  void Write() {
    std::FILE *out = std::fopen(m_path.c_str(), "w");
    if (!out)
      return;
    const HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    SymInitialize(process, nullptr, TRUE);
    std::map<std::string, std::uint64_t> modules;
    std::map<std::string, std::uint64_t> functions, callers, deep, guest;
    std::map<std::uint32_t, std::uint64_t> guest_pcs;
    std::map<std::string, std::uint64_t> lines;
    for (const Sample &s : m_samples) {
      const Name here = Resolve(process, s.frame[0]);
      ++modules[here.module];
      ++functions[here.module + "!" + here.function];
      std::string chain = here.module + "!" + here.function;
      for (int level = 1; level < kFrames && s.frame[level]; ++level) {
        const Name up = Resolve(process, s.frame[level]);
        chain += "  <-  " + up.module + "!" + up.function;
        if (level == 2)
          ++callers[chain];
      }
      if (here.module == "MP7NativeHost") {
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof(line);
        DWORD column = 0;
        if (SymGetLineFromAddr64(process, s.frame[0], &column, &line)) {
          std::string file = line.FileName;
          file = file.substr(file.find_last_of("\\/") + 1);
          ++lines[here.function + "  " + file + ":" + std::to_string(line.LineNumber)];
        }
      }
      if (here.module != "MP7NativeHost" && here.module.find("recomp") == std::string::npos)
        ++deep[chain];
      if (here.module.find("recomp") != std::string::npos ||
          here.module.find("overlays") != std::string::npos)
        ++guest_pcs[s.guest_pc & ~0xFFu];
    }
    SymCleanup(process);
    const auto total = static_cast<double>(std::max<std::size_t>(m_samples.size(), 1));
    const auto print = [&](const char *title, const auto &counts, std::size_t limit) {
      std::vector<std::pair<std::uint64_t, std::string>> sorted;
      for (const auto &[key, count] : counts) {
        char text[64];
        if constexpr (std::is_same_v<std::decay_t<decltype(key)>, std::uint32_t>)
          std::snprintf(text, sizeof(text), "guest 0x%08X..", key);
        sorted.emplace_back(count, [&] {
          if constexpr (std::is_same_v<std::decay_t<decltype(key)>, std::uint32_t>)
            return std::string(text);
          else
            return key;
        }());
      }
      std::sort(sorted.rbegin(), sorted.rend());
      std::fprintf(out, "== %s\n", title);
      for (std::size_t i = 0; i < sorted.size() && i < limit; ++i)
        std::fprintf(out, "%6.2f%%  %8llu  %s\n", 100 * sorted[i].first / total,
                     static_cast<unsigned long long>(sorted[i].first), sorted[i].second.c_str());
      std::fprintf(out, "\n");
    };
    std::fprintf(out, "%zu samples of the guest thread\n\n", m_samples.size());
    print("by module", modules, 40);
    print("by function", functions, 80);
    print("by function and two callers", callers, 80);
    print("host lines", lines, 50);
    print("outside the host and the module, five callers", deep, 30);
    print("guest pc (256-byte blocks) while in module/overlay code", guest_pcs, 40);
    std::fclose(out);
    std::fprintf(stderr, "[sampler] %zu samples written to %s\n", m_samples.size(), m_path.c_str());
  }

  std::string m_path;
  HANDLE m_thread;
  const volatile std::uint32_t *m_guest_pc;
  std::vector<Sample> m_samples;
  std::unordered_map<DWORD64, Name> m_names;
  std::atomic<bool> m_stop{false};
  std::thread m_worker;
};

} // namespace

std::unique_ptr<Sampler> Sampler::StartForThisThread(const std::string &path,
                                                     const volatile std::uint32_t *guest_pc) {
  HANDLE thread = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &thread,
                       THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                       FALSE, 0))
    return nullptr;
  std::fprintf(stderr, "[sampler] sampling the guest thread to %s\n", path.c_str());
  return std::make_unique<WinSampler>(path, thread, guest_pc);
}

} // namespace gp7

#else

namespace gp7 {
std::unique_ptr<Sampler> Sampler::StartForThisThread(const std::string &,
                                                     const volatile std::uint32_t *) {
  return nullptr;
}
} // namespace gp7

#endif
