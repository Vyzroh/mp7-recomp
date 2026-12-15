// MP7NativeHost: runs the recompiled game on the native machine, without the
// emulator core. Headless for now: no picture and no sound yet.
//
//   MP7NativeHost --game <extracted game> --module <gGP7E01_recomp.dll>
//                 [--native-overlays <overlay library>] [--native-io <parts>]
//                 [--user-dir <folder>] [--seconds <guest seconds>] [--deterministic]
//                 [--rtc <seconds since 2000>] [--pace] [--watchdog <seconds>]
//                 [--video <Null|Vulkan|D3D12|D3D>]  (only with GP7RUNTIME_WITH_GP7VIDEO)
//                 [--start-at <overlay> [--start-players <people, default 1>]]  (as the runner's)
//                 [--gpu-thread]  (the GPU on its own thread; not with --deterministic)
//                 [--window [--unthrottled]]  (needs --video: a window with live input, real time)
//                 [--automation-dir <folder>]  (status.txt, stop and screenshot commands)
//                 [--replay <script>]  (its pad lines and end; tests/replay)
//                 [--audio <none|sdl>]  (with --native-io audio; none mixes without playing)
//
// The same environment variables as the runner give comparable traces, for
// example MP7_DISC_TRACE=<file> for the disc reads.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <string_view>

#include "audio_gp7.hpp"
#include "Common/MsgHandler.h"
#include "boot.hpp"
#include "core.hpp"
#include "devices.hpp"
#include "mp7_hle.hpp"
#include "native_host.hpp"
#ifdef GP7RUNTIME_WITH_GP7VIDEO
#include "gp7video/video_core.hpp"
#include "video_gp7.hpp"
#include "window_sdl.hpp"
#endif

namespace {

constexpr std::int64_t kGcEpoch = 0x386D4380;  // 2000-01-01 00:00:00 in Unix time
constexpr std::uint64_t kDeterministicRtc = 157'766'400;  // 2005-01-01, seconds since 2000

int Usage() {
  std::fprintf(stderr,
               "usage: MP7NativeHost --game <folder> --module <file> [--native-overlays <file>]\n"
               "       [--native-io <parts>] [--user-dir <folder>] [--seconds <n>]\n"
               "       [--deterministic] [--rtc <seconds since 2000>] [--pace]\n"
               "       [--watchdog <seconds, 0 = off>] [--audio <none|sdl>]\n");
  return 2;
}

// Seconds since 2000 in local time, as the emulator's clock chip.
std::uint64_t LocalRtc() {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &now);
  const std::int64_t offset = static_cast<std::int64_t>(_mkgmtime(&local)) - now;
#else
  localtime_r(&now, &local);
  const std::int64_t offset = local.tm_gmtoff;
#endif
  return static_cast<std::uint64_t>(now + offset - kGcEpoch);
}

// The emulator code's alerts (asserts, panics) never open a window here: each
// goes to stderr and makes the run fail with exit code 9 at the end.
bool s_alerted = false;
bool LogAlert(const char *caption, const char *text, bool, Common::MsgType) {
  s_alerted = true;
  std::fprintf(stderr, "[alert] %s: %s\n", caption, text);
  return true;  // go on, as "Ignore" would
}

std::uint32_t Be32(gp7::Core &core, std::uint32_t address) {
  address &= 0x01FFFFFF;
  if (address + 4 > core.RamSize())
    return 0;
  const std::uint8_t *p = core.Ram() + address;
  return std::uint32_t{p[0]} << 24 | std::uint32_t{p[1]} << 16 | std::uint32_t{p[2]} << 8 | p[3];
}

// GP7_THREADS=1: the library's thread list at the end, each with its state,
// priority, saved pc and the first return addresses of its stack.
void DumpThreads(gp7::Core &core) {
  std::uint32_t thread = Be32(core, 0x800000DC);
  const std::uint32_t current = Be32(core, 0x800000E4);
  for (int n = 0; thread && n < 32; ++n) {
    const std::uint32_t state_word = Be32(core, thread + 0x2C8);
    std::fprintf(stderr, "[threads] %08X%s state %u prio %u pc %08X lr %08X stack:", thread,
                 thread == current ? " (current)" : "", state_word >> 16, Be32(core, thread + 0x2D0),
                 Be32(core, thread + 0x198), Be32(core, thread + 0x84));
    std::uint32_t sp = Be32(core, thread + 4);
    for (int f = 0; f < 10 && sp >= 0x80000000 && sp < 0x81800000; ++f) {
      sp = Be32(core, sp);
      if (sp < 0x80000000 || sp >= 0x81800000)
        break;
      std::fprintf(stderr, " %08X", Be32(core, sp + 4));
    }
    std::fprintf(stderr, "\n");
    thread = Be32(core, thread + 0x2FC);
  }
}

} // namespace

int main(int argc, char **argv) {
  Common::RegisterMsgAlertHandler(LogAlert);
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // logs read while it runs
  std::string automation, start_at, script, shots, game, module, overlays, user, video_backend, audio = "none", parts = "all,audio";
  gp7::RunOptions run;
  int players = 1;
  bool windowed = false, unthrottled = false, gpu_thread = false;
  std::uint64_t rtc = 0;
  bool rtc_set = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    const auto value = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s needs a value\n", argv[i]);
        std::exit(Usage());
      }
      return argv[++i];
    };
    if (arg == "--game") game = value();
    else if (arg == "--module") module = value();
    else if (arg == "--native-overlays") overlays = value();
    else if (arg == "--native-io") parts = value();
    else if (arg == "--user-dir") user = value();
    else if (arg == "--seconds") run.seconds = std::stod(value());
    else if (arg == "--deterministic") run.deterministic = true;
    else if (arg == "--rtc") { rtc = std::stoull(value()); rtc_set = true; }
    else if (arg == "--pace") run.pace = true;
    else if (arg == "--watchdog") run.watchdog_seconds = std::stod(value());
    else if (arg == "--video") video_backend = value();
    else if (arg == "--audio") audio = value();
    else if (arg == "--replay") script = value();
    else if (arg == "--shots") shots = value();
    else if (arg == "--start-at") start_at = value();
    else if (arg == "--automation-dir") automation = value();
    else if (arg == "--start-players") players = std::stoi(value());
    else if (arg == "--headless") windowed = false;
    else if (arg == "--window") windowed = true;
    else if (arg == "--unthrottled") unthrottled = true;
    else if (arg == "--gpu-thread") gpu_thread = true;
    else {
      std::fprintf(stderr, "unknown option %s\n", argv[i]);
      return Usage();
    }
  }
  if (game.empty() || module.empty())
    return Usage();
  if (!rtc_set)
    rtc = run.deterministic ? kDeterministicRtc : LocalRtc();

  mp7::hle::Options options;
  std::string error;
  if (!mp7::hle::ParseSubsystems(parts, &options, &error)) {
    std::fprintf(stderr, "--native-io: %s\n", error.c_str());
    return 2;
  }
  if (!options.disc)
    std::fprintf(stderr, "[native] without the disc part there is no drive; the game will wait\n");
  options.game_root = game;
  options.user_directory = user;

  gp7::Core core;
  if (!core.LoadModule(module, overlays))
    return 1;
  std::unique_ptr<gp7::Window> window;  // before the renderer, so it goes after it
  std::unique_ptr<gp7::VideoPort> video;
  if (!video_backend.empty() && video_backend != "none") {
#ifdef GP7RUNTIME_WITH_GP7VIDEO
    if (windowed) {
      window = gp7::Window::Open("Mario Party 7", 960, 720);
      if (!window)
        return 1;
    }
    video = gp7::MakeGp7Video(core, video_backend, window.get(), gpu_thread && !run.deterministic);
    if (!video)
      return 1;
#else
    std::fprintf(stderr, "--video: built without the renderer (GP7RUNTIME_WITH_GP7VIDEO)\n");
    return 2;
#endif
  } else {
    video = gp7::MakeNullVideo(core);
  }
  core.SetVideo(video.get());
  const auto devices = gp7::InstallDevices(core, *video);
  if (audio != "none" && audio != "sdl") {
    std::fprintf(stderr, "--audio: none or sdl\n");
    return 2;
  }
  gp7::SetAudioMachine(core, *devices, user, std::filesystem::absolute(argv[0]).parent_path(),
                       audio == "sdl");
  // The time base counts 40.5 MHz ticks; the library's clock adds the bias at 0x800030D8.
  if (!gp7::Boot(core, game, rtc * (gp7::Machine::kCyclesPerSecond / 12)))
    return 1;
  gp7::NativeHost host(core, user);
#ifdef GP7RUNTIME_WITH_GP7VIDEO
  // Shots of the script go next to it as <shot dir>/<name>.png (--shots <folder>).
  if (video_backend != "" && video_backend != "none")
    host.SetShot([](const std::string &path) { gp7video::SaveScreenshot(path); }, shots);
#endif
  if (!script.empty() && !host.LoadScript(script, &error)) {
    std::fprintf(stderr, "--replay: %s\n", error.c_str());
    return 2;
  }
  if (window) {
    host.SetWindow(window.get());
    run.pace = !unthrottled;  // in a window: real time, unless asked otherwise
  }
  if (!automation.empty())
    host.SetAutomation(automation);
  if (!start_at.empty())
    host.StartAt(start_at, players);
  gp7::Install(host, std::move(options));

  const auto started = std::chrono::steady_clock::now();
  const int result = core.Run(run);
  const double real =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  core.PrintStats();
  if (std::getenv("GP7_THREADS")) {
    DumpThreads(core);
    for (std::uint32_t at : {0x00307FA0u, 0x003084A0u, 0x0039DFA0u})
      std::fprintf(stderr, "[ram] %08X: %08X %08X %08X %08X\n", at, Be32(core, at),
                   Be32(core, at + 4), Be32(core, at + 0x10000), Be32(core, at + 0x30000));
  }
  mp7::host::Registry::PrintStats();
  std::fprintf(stderr, "[native] %.2f s real time\n", real);
  if (result == 0 && !host.StartAtReached()) {
    std::fprintf(stderr, "[native] --start-at: the target wasn't reached; exit code 5\n");
    return 5;
  }
  if (s_alerted && result == 0) {
    std::fprintf(stderr, "[native] an alert was raised (see [alert] lines); exit code 9\n");
    return 9;
  }
  return result;
}
