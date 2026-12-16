// SPDX-License-Identifier: GPL-2.0-or-later
// What the native host calls: VideoCommon and a backend, with no Dolphin Core underneath.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "gp7video/video_host.hpp"

namespace gp7video
{
enum class WindowKind
{
  Headless,
  Win32,
  X11,
  Wayland,
  MacOS,
};

struct InitOptions
{
  // "Null", "Vulkan", "D3D12" or "D3D" (D3D11). Empty means the configured default.
  std::string backend = "Null";
  // GPU work on its own thread (the current runner's CPUThread=True). False runs the GPU on the
  // guest thread from scheduled events, which is deterministic.
  bool dual_core = false;
  WindowKind window = WindowKind::Headless;
  void* display_connection = nullptr;
  void* render_window = nullptr;
  void* render_surface = nullptr;
  float render_surface_scale = 1.0f;
  // Folder for the shader cache and other user files. Empty leaves Dolphin's user paths alone.
  std::string user_dir;
  // Output shape: "auto", "4:3", "16:9" or "stretch" (Dolphin's aspect modes). The game's own
  // 16:9 comes from a patch set; this only shapes the picture.
  std::string aspect = "auto";
  // Dolphin's on-screen stats: FPS, frame times with their graph, and speed.
  bool performance_overlay = false;
  // config.ini [Video] options, as the runner sets them (dolphin_runtime.cpp). None of them
  // changes what the guest sees: EFB peeks are off and EFB/XFB copies stay on the GPU.
  // Internal resolution as a multiple of 640x528 (GFX_EFB_SCALE); 0 = fit the window.
  int efb_scale = 1;
  // Anti-aliasing samples, 1 (off), 2, 4 or 8 (GFX_MSAA); `ssaa` supersamples them (GFX_SSAA).
  // A count the backend can't do falls back to 1 (VideoConfig::VerifyValidity).
  unsigned int msaa = 1;
  bool ssaa = false;
  // Forced anisotropy as log2, 0 (1x) to 4 (16x); -1 is the game's own (GFX_ENHANCE_MAX_ANISOTROPY).
  int anisotropy_log2 = -1;
  // Output scaling (GFX_ENHANCE_OUTPUT_RESAMPLING): "default", "bilinear", "bicubic",
  // "sharp_bilinear" or "area".
  std::string scaling_filter = "default";
  bool vsync = false;  // GFX_VSYNC
  // GFX_SHADER_COMPILATION_MODE: "hybrid" draws with ubershaders until the specialised shader is
  // ready (and, with a window, builds the cache before the game starts); "async_skip" skips
  // drawing what has no shader yet.
  std::string shader_mode = "hybrid";
  // Runs first on the GPU thread (dual-core only), e.g. to choose its CPU core.
  std::function<void()> on_gpu_thread_start;
};

// Starts the renderer. In dual-core mode this spawns the GPU thread and returns once the
// backend is up. Call on the guest thread, before the guest runs.
bool Init(VideoHost& host, const InitOptions& options);
// Stops the GPU thread and the backend.
void Shutdown();
bool IsInitialized();

// A guest store to the write-gather pipe page (0xCC008000). `size` is 1, 2, 4 or 8 bytes;
// `value` holds the stored bits in its low bytes, as the guest wrote them.
void PipeWrite(std::uint64_t value, std::uint32_t size);
// WPAR bit 0 ("BNE"). Always false, as in Dolphin: the SDK's display-list redirection waits for
// it to clear.
bool PipeHasData();
void PipeReset();

// Video registers at their physical addresses: CP 0x0C000000, PE 0x0C001000 and the PI FIFO
// registers 0x0C00300C (base), 0x0C003010 (end), 0x0C003014 (write pointer) and 0x0C003018
// (reset). Other PI registers belong to the host.
bool IsVideoRegister(std::uint32_t physical_address);
std::uint32_t ReadRegister(std::uint32_t physical_address, std::uint32_t size);
void WriteRegister(std::uint32_t physical_address, std::uint32_t value, std::uint32_t size);

// The VI scans out a field showing the XFB at `xfb_address` (guest address). Call on the guest
// thread at each retrace that has a frame buffer.
void OutputXfb(std::uint32_t xfb_address, std::uint32_t width, std::uint32_t stride,
               std::uint32_t height, std::uint64_t ticks);

// End of each VI field, whether or not it showed a frame.
void EndOfField();

// Host loop helpers, mirroring what Dolphin's Core does.
void SetEmulatorRunning(bool running);  // pause or resume the GPU thread
void FlushGpu();                        // wait until the GPU caught up (idle skipping)
void GpuMaySleep();                     // call about 1000 times a second in dual-core mode

// Asks the backend to save the next presented frame as a PNG.
void SaveScreenshot(const std::string& path);
// Shows or hides the on-screen FPS and frame-pacing stats. Any thread.
void SetPerformanceOverlay(bool on);
bool PerformanceOverlay();
// Tells the backend the window was resized or changed fullscreen mode.
void SurfaceResized();

// For profiling, since Init: VI swaps the renderer was given, the frames it presented
// (a swap that shows the frame already on screen isn't presented again) and the
// shaders it created (from the disk cache, precompiled or compiled while running).
// Any thread.
struct VideoCounts
{
  std::uint64_t swaps = 0, presented = 0;
  int shaders = 0;
};
VideoCounts GetVideoCounts();
}  // namespace gp7video
