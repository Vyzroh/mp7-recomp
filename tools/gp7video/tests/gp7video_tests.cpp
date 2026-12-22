// SPDX-License-Identifier: GPL-2.0-or-later
// Byte-stream tests for gp7video: no game data, no window. Null backend by default.
// Exit code 0 when every check passes.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "Common/Config/Config.h"
#include "Common/MsgHandler.h"

#include "gp7video/video_core.hpp"
#include "gp7video/video_host.hpp"

namespace
{
int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                                                \
  do                                                                                               \
  {                                                                                                \
    ++g_checks;                                                                                    \
    if (!(cond))                                                                                   \
    {                                                                                              \
      ++g_failures;                                                                                \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                         \
    }                                                                                              \
  } while (0)

#define CHECK_EQ(a, b)                                                                             \
  do                                                                                               \
  {                                                                                                \
    ++g_checks;                                                                                    \
    const auto va_ = (a);                                                                          \
    const auto vb_ = (b);                                                                          \
    if (!(va_ == vb_))                                                                             \
    {                                                                                              \
      ++g_failures;                                                                                \
      std::fprintf(stderr, "FAIL %s:%d: %s == %s (%#llx vs %#llx)\n", __FILE__, __LINE__, #a, #b, \
                   static_cast<unsigned long long>(va_), static_cast<unsigned long long>(vb_));    \
    }                                                                                              \
  } while (0)

constexpr std::uint32_t kRamSize = 24 * 1024 * 1024;

// A deterministic single-thread host: events run when the test advances time.
class TestHost final : public gp7video::VideoHost
{
public:
  TestHost() : m_ram(kRamSize, 0) {}

  std::uint8_t* GuestRam() override { return m_ram.data(); }
  std::uint32_t GuestRamSize() override { return kRamSize; }

  void SetInterrupt(std::uint32_t cause_mask, bool asserted) override
  {
    for (std::uint32_t bit = 1; bit != 0; bit <<= 1)
    {
      if ((cause_mask & bit) == 0)
        continue;
      if (asserted && (m_cause & bit) == 0)
        ++m_rising[bit];
      if (asserted)
        m_cause |= bit;
      else
        m_cause &= ~bit;
    }
  }

  void ScheduleEvent(std::int64_t cycles, EventCallback callback, void* context,
                     std::uint64_t userdata, bool) override
  {
    std::lock_guard lock(m_mutex);
    const std::int64_t when = static_cast<std::int64_t>(m_now) + (cycles < 0 ? 0 : cycles);
    m_events.emplace(std::make_pair(when, m_order++), Event{callback, context, userdata});
  }

  void ForceSafePoint() override {}
  std::uint64_t GuestTicks() override { return m_now; }
  std::uint32_t TicksPerSecond() override { return 486000000u; }
  TimePoint HostTimeForTicks(std::int64_t) override { return std::chrono::steady_clock::now(); }
  void SleepUntil(TimePoint) override {}
  float ViAspectRatio() override { return 4.0f / 3.0f; }
  std::uint32_t ViRefreshNumerator() override { return 60000; }
  std::uint32_t ViRefreshDenominator() override { return 1001; }
  void FrameDone() override { ++m_frames_done; }

  // Runs every event due within the next `cycles`.
  void Run(std::uint64_t cycles)
  {
    const std::uint64_t target = m_now + cycles;
    for (;;)
    {
      Event event;
      std::int64_t when;
      {
        std::lock_guard lock(m_mutex);
        if (m_events.empty() || m_events.begin()->first.first > static_cast<std::int64_t>(target))
          break;
        when = m_events.begin()->first.first;
        event = m_events.begin()->second;
        m_events.erase(m_events.begin());
      }
      if (when > static_cast<std::int64_t>(m_now))
        m_now = static_cast<std::uint64_t>(when);
      event.callback(event.context, event.userdata, 0);
    }
    m_now = target;
  }

  std::uint8_t* Ram(std::uint32_t address) { return m_ram.data() + (address & 0x01FFFFFF); }
  bool Asserted(std::uint32_t bit) const { return (m_cause & bit) != 0; }
  int Rising(std::uint32_t bit) { return m_rising[bit]; }
  int FramesDone() const { return m_frames_done; }

private:
  struct Event
  {
    EventCallback callback = nullptr;
    void* context = nullptr;
    std::uint64_t userdata = 0;
  };

  std::vector<std::uint8_t> m_ram;
  std::mutex m_mutex;
  std::map<std::pair<std::int64_t, std::uint64_t>, Event> m_events;
  std::uint64_t m_order = 0;
  std::uint64_t m_now = 0;
  std::uint32_t m_cause = 0;
  std::map<std::uint32_t, int> m_rising;
  int m_frames_done = 0;
};

std::uint32_t ReadBe32(const std::uint8_t* p)
{
  return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) |
         p[3];
}

void WriteBe32(std::uint8_t* p, std::uint32_t v)
{
  p[0] = static_cast<std::uint8_t>(v >> 24);
  p[1] = static_cast<std::uint8_t>(v >> 16);
  p[2] = static_cast<std::uint8_t>(v >> 8);
  p[3] = static_cast<std::uint8_t>(v);
}

// CP, PE and PI register helpers (physical addresses).
constexpr std::uint32_t kCp = 0x0C000000;
constexpr std::uint32_t kPe = 0x0C001000;
constexpr std::uint32_t kPiFifoBase = 0x0C00300C;
constexpr std::uint32_t kPiFifoEnd = 0x0C003010;
constexpr std::uint32_t kPiFifoWptr = 0x0C003014;

void WriteCp32(std::uint32_t lo_offset, std::uint32_t value)
{
  gp7video::WriteRegister(kCp + lo_offset, value & 0xFFFF, 2);
  gp7video::WriteRegister(kCp + lo_offset + 2, value >> 16, 2);
}

std::uint32_t ReadCp32(std::uint32_t lo_offset)
{
  return gp7video::ReadRegister(kCp + lo_offset, 2) |
         (gp7video::ReadRegister(kCp + lo_offset + 2, 2) << 16);
}

// Bytes sent so far in the current stream, to pad to whole 32-byte bursts.
std::uint32_t g_stream_bytes = 0;

void Pipe8(std::uint8_t v)
{
  gp7video::PipeWrite(v, 1);
  g_stream_bytes += 1;
}
void Pipe32(std::uint32_t v)
{
  gp7video::PipeWrite(v, 4);
  g_stream_bytes += 4;
}
void PadToBurst()
{
  while (g_stream_bytes % 32 != 0)
    Pipe8(0x00);  // GX NOP
}
void LoadBp(std::uint8_t reg, std::uint32_t value)
{
  Pipe8(0x61);
  Pipe32((std::uint32_t{reg} << 24) | (value & 0x00FFFFFF));
}

// Display-list redirection: GP not linked, the pipe fills guest RAM at the PI write pointer.
void TestUnlinkedPipeToRam(TestHost& host)
{
  constexpr std::uint32_t base = 0x00300000;
  gp7video::WriteRegister(kCp + 0x02, 0, 2);  // CP control: read and link off
  gp7video::WriteRegister(kPiFifoBase, base, 4);
  gp7video::WriteRegister(kPiFifoEnd, base + 0x1000 - 32, 4);
  gp7video::WriteRegister(kPiFifoWptr, base, 4);

  CHECK(!gp7video::PipeHasData());
  for (std::uint32_t i = 0; i < 16; ++i)
    gp7video::PipeWrite(0x11223344u + i, 4);
  for (std::uint32_t i = 0; i < 16; ++i)
    CHECK_EQ(ReadBe32(host.Ram(base + 4 * i)), 0x11223344u + i);
  CHECK_EQ(gp7video::ReadRegister(kPiFifoWptr, 4), base + 64);

  // Mixed sizes keep their order and guest byte order.
  gp7video::PipeWrite(0xAB, 1);
  gp7video::PipeWrite(0xCDEF, 2);
  gp7video::PipeWrite(0x0102030405060708ull, 8);
  for (int i = 0; i < 21; ++i)
    gp7video::PipeWrite(0xEE, 1);
  const std::uint8_t expected[] = {0xAB, 0xCD, 0xEF, 1, 2, 3, 4, 5, 6, 7, 8, 0xEE};
  CHECK(std::memcmp(host.Ram(base + 64), expected, sizeof(expected)) == 0);
  CHECK_EQ(gp7video::ReadRegister(kPiFifoWptr, 4), base + 96);

  // Wrap: a burst at the end pointer moves the write pointer back to the base.
  gp7video::WriteRegister(kPiFifoEnd, base + 128, 4);
  gp7video::WriteRegister(kPiFifoWptr, base + 128, 4);
  for (std::uint32_t i = 0; i < 8; ++i)
    gp7video::PipeWrite(0xCAFE0000u + i, 4);
  CHECK_EQ(ReadBe32(host.Ram(base + 128)), 0xCAFE0000u);
  CHECK_EQ(gp7video::ReadRegister(kPiFifoWptr, 4), base);

  // A partial burst stays in the pipe until it is full.
  gp7video::WriteRegister(kPiFifoWptr, base + 256, 4);
  std::memset(host.Ram(base + 256), 0, 32);
  gp7video::PipeWrite(0x55667788, 4);
  CHECK_EQ(ReadBe32(host.Ram(base + 256)), 0u);
  CHECK_EQ(gp7video::ReadRegister(kPiFifoWptr, 4), base + 256);
  gp7video::PipeReset();
}

// Linked FIFO: commands reach the GPU, tokens and draw-done come back as interrupts.
void SetUpLinkedFifo(std::uint32_t base, std::uint32_t size)
{
  const std::uint32_t end = base + size - 32;
  gp7video::WriteRegister(kCp + 0x02, 0, 2);
  WriteCp32(0x20, base);         // FIFO base
  WriteCp32(0x24, end);          // FIFO end
  WriteCp32(0x28, size - 0x4000);  // high watermark
  WriteCp32(0x2C, 0x4000);       // low watermark
  WriteCp32(0x30, 0);            // read-write distance
  WriteCp32(0x34, base);         // write pointer
  WriteCp32(0x38, base);         // read pointer
  gp7video::WriteRegister(kPiFifoBase, base, 4);
  gp7video::WriteRegister(kPiFifoEnd, end, 4);
  gp7video::WriteRegister(kPiFifoWptr, base, 4);
  gp7video::WriteRegister(kCp + 0x02, 0x11, 2);  // GP read enable + GP link enable
  g_stream_bytes = 0;
}

void TestTokenAndDrawDone(TestHost& host)
{
  constexpr std::uint32_t base = 0x00400000;
  SetUpLinkedFifo(base, 0x20000);
  gp7video::WriteRegister(kPe + 0x0A, 0x3, 2);  // token and finish interrupts enabled

  LoadBp(0x48, 0x1234);  // PE token with interrupt
  LoadBp(0x45, 0x02);    // draw done
  PadToBurst();
  CHECK_EQ(ReadCp32(0x34), base + 32);  // CP write pointer followed the burst

  host.Run(2'000'000);

  CHECK_EQ(gp7video::ReadRegister(kPe + 0x0E, 2), 0x1234u);
  CHECK(host.Asserted(gp7video::kIntPeToken));
  CHECK(host.Asserted(gp7video::kIntPeFinish));
  CHECK_EQ(host.Rising(gp7video::kIntPeToken), 1);
  CHECK_EQ(host.FramesDone(), 1);
  CHECK_EQ(ReadCp32(0x38), ReadCp32(0x34));  // GPU read everything
  CHECK_EQ(ReadCp32(0x30), 0u);              // distance back to zero

  // Acknowledge both, as the SDK's PE handlers do.
  gp7video::WriteRegister(kPe + 0x0A, 0x3 | 0x4 | 0x8, 2);
  CHECK(!host.Asserted(gp7video::kIntPeToken));
  CHECK(!host.Asserted(gp7video::kIntPeFinish));
}

// GXCallDisplayList: the GPU reads the list from guest RAM.
void TestDisplayListCall(TestHost& host)
{
  constexpr std::uint32_t list = 0x00100000;
  std::uint8_t* p = host.Ram(list);
  std::memset(p, 0, 64);
  p[0] = 0x61;
  WriteBe32(p + 1, (0x47u << 24) | 0x5678);  // PE token without interrupt
  p[5] = 0x61;
  WriteBe32(p + 6, (0x48u << 24) | 0x9ABC);  // PE token with interrupt

  constexpr std::uint32_t base = 0x00500000;
  SetUpLinkedFifo(base, 0x20000);
  gp7video::WriteRegister(kPe + 0x0A, 0x1, 2);
  const int before = host.Rising(gp7video::kIntPeToken);

  Pipe8(0x40);  // CALL_DL
  Pipe32(list);
  Pipe32(32);
  PadToBurst();
  host.Run(2'000'000);

  CHECK_EQ(gp7video::ReadRegister(kPe + 0x0E, 2), 0x9ABCu);
  CHECK_EQ(host.Rising(gp7video::kIntPeToken), before + 1);
  CHECK_EQ(ReadCp32(0x38), ReadCp32(0x34));
}

// The FIFO wraps from its end back to its base.
void TestFifoWrap(TestHost& host)
{
  constexpr std::uint32_t base = 0x00600000;
  constexpr std::uint32_t size = 0x8000;
  SetUpLinkedFifo(base, size);
  gp7video::WriteRegister(kPe + 0x0A, 0x1, 2);

  // Fill to the end in 32-byte bursts of NOPs, then one token burst that lands at the end.
  for (std::uint32_t i = 0; i < size / 32 - 1; ++i)
  {
    for (int j = 0; j < 32; ++j)
      Pipe8(0x00);
    if (i % 64 == 0)
      host.Run(100'000);
  }
  host.Run(2'000'000);
  LoadBp(0x47, 0x0BAD);
  PadToBurst();
  CHECK_EQ(ReadCp32(0x34), base);  // write pointer wrapped
  host.Run(2'000'000);
  CHECK_EQ(gp7video::ReadRegister(kPe + 0x0E, 2), 0x0BADu);
  CHECK_EQ(ReadCp32(0x38), base);  // read pointer wrapped too
  CHECK_EQ(ReadCp32(0x30), 0u);
}

void TestRegisterSet()
{
  CHECK(gp7video::IsVideoRegister(0x0C000002));
  CHECK(gp7video::IsVideoRegister(0x0C00100E));
  CHECK(gp7video::IsVideoRegister(0x0C00300C));
  CHECK(gp7video::IsVideoRegister(0x0C003018));
  CHECK(!gp7video::IsVideoRegister(0x0C003000));  // PI interrupt cause: host
  CHECK(!gp7video::IsVideoRegister(0x0C002000));  // VI: host
  CHECK(!gp7video::IsVideoRegister(0x0C008000));  // the pipe itself
}
#ifdef _WIN32
// Prints where a crash happened (offset into the program, to look up in the link map).
LONG WINAPI ReportCrash(EXCEPTION_POINTERS* info)
{
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
  std::fprintf(stderr, "crash: code %#lx at program+%#llx (absolute %#llx)\n",
               info->ExceptionRecord->ExceptionCode, static_cast<unsigned long long>(at - base),
               static_cast<unsigned long long>(at));
  return EXCEPTION_CONTINUE_SEARCH;
}
#endif
}  // namespace

int main(int argc, char** argv)
{
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
  SetUnhandledExceptionFilter(ReportCrash);
#endif
  Common::SetEnableAlert(false);
  Config::Init();

  // gp7video_tests [--backend NAME] [user folder]. The default backend is Null; a real
  // backend (Vulkan, D3D12, D3D) runs the same byte streams with no window.
  std::string backend = "Null";
  std::filesystem::path base = std::filesystem::temp_directory_path();
  for (int i = 1; i < argc; ++i)
  {
    if (std::strcmp(argv[i], "--backend") == 0 && i + 1 < argc)
      backend = argv[++i];
    else
      base = argv[i];
  }
  const std::filesystem::path user = base / "gp7video-test-user";
  std::error_code error;
  std::filesystem::create_directories(user, error);

  TestHost host;
  gp7video::InitOptions options;
  options.backend = backend;
  options.dual_core = false;
  options.user_dir = user.string() + "/";
  std::printf("Init %s\n", backend.c_str());
  if (!gp7video::Init(host, options))
  {
    std::fprintf(stderr, "FAIL: gp7video::Init with the %s backend\n", backend.c_str());
    return 1;
  }

  std::printf("TestRegisterSet\n");
  TestRegisterSet();
  std::printf("TestUnlinkedPipeToRam\n");
  TestUnlinkedPipeToRam(host);
  std::printf("TestTokenAndDrawDone\n");
  TestTokenAndDrawDone(host);
  std::printf("TestDisplayListCall\n");
  TestDisplayListCall(host);
  std::printf("TestFifoWrap\n");
  TestFifoWrap(host);

  std::printf("Shutdown\n");
  gp7video::Shutdown();
  Config::Shutdown();

  std::printf("gp7video tests (%s): %d checks, %d failed\n", backend.c_str(), g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
