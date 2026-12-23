// SPDX-License-Identifier: GPL-2.0-or-later
// What the native host calls: VideoCommon and a backend, with no Dolphin Core underneath.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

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
  // Present cap: 60 presents every field, 30 presents at most every second field. The guest
  // still runs at 59.94 fields a second. Ignored by a precompile run.
  int frame_rate_cap = 60;
  // GFX_SHADER_COMPILATION_MODE: "hybrid" draws with ubershaders until the specialised shader is
  // ready (and, with a window, builds the cache before the game starts); "async_skip" skips
  // drawing what has no shader yet.
  std::string shader_mode = "hybrid";
  // Which GPU to use (Dolphin's GFX_ADAPTER): an index into the backend's adapter list, or a
  // case-insensitive part of an adapter's name. Empty keeps the default (adapter 0). No match
  // logs a warning and keeps the default. `gpu_source` only labels the log line ("--gpu").
  std::string gpu;
  std::string gpu_source = "--gpu";
  // Runs first on the GPU thread (dual-core only), e.g. to choose its CPU core.
  std::function<void()> on_gpu_thread_start;
  // Precompile run: Init compiles every known pipeline (shader caches, .uidcache and
  // .uberuidcache in <user_dir>/Cache) and returns when all are done, also without a window.
  // `shader_progress(completed, total)` is then called about 30 times a second instead of
  // drawing Dolphin's progress screen.
  bool precompile_shaders = false;
  std::function<void(std::size_t completed, std::size_t total)> shader_progress;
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

// The write-gather pipe's buffer for the guest thread's inline stores (see GXRuntime cpu.h,
// gather_pipe_store). `count` is the pipe's fill count inside the buffer at `base`; `burst` is
// CheckGatherPipe: call it right after an append once 32 or more bytes are queued. Same bytes,
// burst boundaries and timing as PipeWrite.
struct GatherPipeAccess
{
  std::uint8_t* base = nullptr;
  std::size_t* count = nullptr;
  void (*burst)() = nullptr;
};
GatherPipeAccess GetGatherPipe();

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
// Shows a brief on-screen message (Dolphin OSD). Any thread.
void ShowOsdMessage(const std::string& message, int duration_ms = 3000);
// Draws a dimmed waiting card over the last presented frame (or black if none yet) and presents it.
// Safe to call repeatedly from the guest thread while blocked waiting for an on-demand pack.
void PresentWaitingOverlay(const std::string& title, const std::string& subtitle,
                           const std::string& hint = {});
// Clears the waiting overlay by presenting the last frame without it.
void ClearWaitingOverlay();
// Shows or hides the on-screen FPS and frame-pacing stats. Any thread.
void SetPerformanceOverlay(bool on);
bool PerformanceOverlay();
// Switches the output aspect mode ("auto", "4:3", "16:9", "stretch") for this session.
void SetAspectRatio(const std::string& aspect);
// Tells the backend the window was resized or changed fullscreen mode.
void SurfaceResized();

// Save-state helpers (call on the guest thread after FlushGpu()).
std::uint32_t StateAbiTag();
bool SaveVideoState(std::vector<std::uint8_t>& out, std::string* error);
bool ValidateVideoState(const std::uint8_t* data, std::size_t size, std::string* error);
bool LoadVideoState(const std::uint8_t* data, std::size_t size, std::string* error);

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

// What the shader cache files are tied to, after Init. Dolphin names them
// <api>-<kind>[-<game id>]-<host config>.cache in <user_dir>/Cache/Shaders: `api` is "Vulkan" or
// "D3D" (D3D11 and D3D12 share it), `host_config` is the 8-digit hex of the renderer's shader
// host config (GPU features and graphics options). `device` names the GPU and driver (Vulkan:
// name, vendor/device id, pipeline cache UUID; D3D: adapter and driver version)
// and `uid_version` the pipeline UID format; the driver files are only valid for that device.
struct ShaderCacheInfo
{
  std::string backend, api, host_config, device;
  unsigned uid_version = 0;
};
ShaderCacheInfo GetShaderCacheInfo();

// The adapters the backend reported (D3D: DXGI order; Vulkan: physical-device order, the same
// order GFX_ADAPTER indexes) and the one in use, after Init. `chosen` is -1 without a list.
struct GpuSelection
{
  std::vector<std::string> adapters;
  int chosen = -1;
  bool selector_matched = false;  // InitOptions::gpu was set and found
};
GpuSelection GetGpuSelection();

// Layout of the GPU-independent pipeline lists in <user_dir>/Cache: <game id>.uidcache
// (specialised pipelines, Dolphin's) and <game id>.uberuidcache (uber pipelines, gp7's). Both are
// a u32 magic, a u32 version and then fixed-size records.
struct UidCacheFormat
{
  std::uint32_t version = 0;
  std::uint32_t magic = 0, uber_magic = 0;
  std::size_t record_size = 0, uber_record_size = 0;
};
UidCacheFormat GetUidCacheFormat();
}  // namespace gp7video
