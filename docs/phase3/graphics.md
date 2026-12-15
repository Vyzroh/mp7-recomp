# Phase 3: graphics without Dolphin's Core

Design note for B2 option 1 of the plan: keep Dolphin's VideoCommon and one backend, drop `Core` (CPU, CoreTiming, HW devices). Written 2026-12-14 from a read of the source only; nothing was built or run.

Paths are under `lib/ModernGekko/vendor/dolphin/Source/Core` unless they start with `lib/`, `tools/` or `docs/`.
**[Checked]** = read in the source (file, class or function named). **[Assumed]** = not verified.

Audio is in `docs/phase3/audio.md` and the scheduler, interrupts and VI pacing are in `docs/phase3/host-and-timing.md`. This note only states what graphics needs from them.

## 1. How GX data reaches VideoCommon today

### 1.1 The path, step by step

1. **Pipe stores.** Generated code calls the CPU ABI's external write hook (`GXRuntime/include/core/cpu.h`, `external_write`) for any address outside RAM. `StaticRecompCore::HookExternalWrite` (`Core/PowerPC/StaticRecomp/StaticRecompCore_Hooks.cpp`) sends every store to page `0xCC008000` straight to `GPFifoManager::Write8/16/32` **[Checked]**. `mfspr WPAR` reads `GPFifoManager::IsBNE()` in the same file **[Checked]**.
2. **Gather pipe to RAM.** `GPFifoManager::UpdateGatherPipe` (`Core/HW/GPFifo.cpp`) copies each full 32-byte burst to guest RAM at `ProcessorInterfaceManager::m_fifo_cpu_write_pointer`, wraps it between `m_fifo_cpu_base` and `m_fifo_cpu_end`, and calls `CommandProcessorManager::GatherPipeBursted()` **[Checked]**. The buffer itself lives in `PowerPCState` (`gather_pipe_ptr`), and `CheckGatherPipe` calls `JitInterface::CompileExceptionCheck` **[Checked]**.
3. **CP FIFO.** `GatherPipeBursted` (`VideoCommon/CommandProcessor.cpp`) advances `CPWritePointer` and `CPReadWriteDistance` when the GP is linked, then `FifoManager::RunGpu()`. When the GP isn't linked it only runs the GPU on what is already queued **[Checked]**. This is how `GXBeginDisplayList` works: `GXSetCPUFifo` points the PI write pointer at the list buffer and unlinks the GP, so the same pipe stores land in RAM, and `GXEndDisplayList` reads the PI write pointer for the size (`docs/phase0/hardware-access.md`, section 2) **[Checked: source; MP7 behaviour checked in Phase 0]**.
4. **GPU loop.** `FifoManager` (`VideoCommon/Fifo.cpp`): in dual core (`CPUThread = True` in `config/GameSettings/GP7E01.ini`) `RunGpuLoop` runs on its own thread and reads the FIFO from guest RAM with `CopyFromEmu`. In single core or deterministic mode `RunGpuOnCpu` runs from a CoreTiming event (`SyncGPUCallback`, `GPU_TIME_SLOT_SIZE`) **[Checked]**.
5. **Decoder.** `OpcodeDecoder::Run` (`VideoCommon/OpcodeDecoding.cpp`) dispatches CP, XF and BP register loads, indexed XF loads, vertex primitives and `GX_CMD_CALL_DL`. A display-list call reads the list straight from guest RAM with `Memory::MemoryManager::GetPointerForRange` (lines 159 and 181), so asset display lists from `GXCallDisplayList` need nothing special **[Checked]**.
6. **Registers.** `BPStructs.cpp` (`BPWritten`), `CPMemory.cpp`, `XFStructs.cpp`. TMEM preloads and TLUT loads copy from guest RAM (`CopyFromEmu`, BPStructs lines 419 and 617-639). Indexed XF loads and vertex arrays read RAM through `GetPointerForRange` (XFStructs, `VertexLoaderManager.cpp`) **[Checked]**.
7. **Tokens and finish.** BP `PE_DONE`, `PE_TOKEN` and `PE_TOKEN_INT` call `PixelEngineManager::SetFinish` and `SetToken` from the GPU thread. `RaiseEvent` schedules `SetTokenFinish_OnMainThread` through CoreTiming (at least 500 cycles in single core), which then sets the PI interrupt (`INT_CAUSE_PE_TOKEN` / `INT_CAUSE_PE_FINISH`) and calls `Core::FrameUpdateOnCPUThread()` **[Checked: `VideoCommon/PixelEngine.cpp`]**. The guest handlers are `fn_800B85AC` and `fn_800B8678`, and `Hu3DExec` waits on draw done every frame (hardware-access.md section 3) **[Checked in Phase 0]**. CP interrupts (FIFO watermarks, breakpoints) go the same way through `CommandProcessorManager::UpdateInterrupts` **[Checked]**.
8. **Register reads by the SDK.** CP and PE registers are served by `CommandProcessorManager::RegisterMMIO` and `PixelEngineManager::RegisterMMIO` on Dolphin's `MMIO::Mapping` **[Checked]**. `Core/HW/MMIO.h` only needs `Common` and takes `Core::System&` as an opaque parameter, so it is reusable **[Checked]**.
9. **EFB and XFB copies.** BP `0x52` runs `TextureCacheBase::CopyRenderTargetToTexture`. For an XFB copy it then fires `VideoEvents::after_frame_event`, and only with `ImmediateXFB` (off for MP7, `GP7E01.ini`) swaps at once (BPStructs lines 338-372) **[Checked]**.
10. **VI scan-out.** `VideoInterfaceManager::OutputField` (`Core/HW/VideoInterface.cpp`) calls `VideoBackendBase::Video_OutputXFB(addr, width, stride, height, ticks)`. That syncs the GPU, then queues `Presenter::ViSwap` with a host time from `CoreTimingManager::GetTargetHostTime`, and reads the refresh rate from VI and `SystemTimers` **[Checked: `VideoCommon/VideoBackendBase.cpp`]**. `Presenter` reads `VideoInterfaceManager::GetAspectRatio()` and sleeps with `CoreTimingManager::SleepUntil` before presenting **[Checked: `VideoCommon/Present.cpp`]**.
11. **XFB drawn by the CPU** (`OSPanic`, disc error screen). `TextureCacheBase::GetXFBTexture` reads the XFB from RAM. `GetXFBFromCache` drops a cached XFB copy whose RAM hash changed and reloads it from RAM **[Checked: code]**. So CPU drawing should show up as long as the hash covers the changed bytes **[Assumed: not seen on screen in MP7]**.

### 1.2 Who owns what

`Core::System` (`Core/System.h`) owns the VideoCommon objects as well as the hardware: `CommandProcessorManager`, `FifoManager`, `PixelEngineManager`, the vertex, geometry and pixel shader managers, `XFStateManager`, `VideoEvents` and `CustomResourceManager` **[Checked]**. VideoCommon reaches all of them through `Core::System::GetInstance()`. That singleton is the main thing to replace.

Build: `videocommon` links `PUBLIC core`, and `core` links the backends (`VideoCommon/CMakeLists.txt` line 239, `Core/CMakeLists.txt` lines 830-864). So the two form one block today **[Checked]**.

### 1.3 Every Core header that VideoCommon and the backends include

Counted with a grep over `VideoCommon/` (113 `.cpp`, about 45,000 lines) and `VideoBackends/` **[Checked]**.

| Group | Headers (files that include them) | What is used | Thin replacement |
|---|---|---|---|
| Hub | `Core/System.h` (28 VC, 9 backend) | `GetFifo` 28, `GetMemory` 15, `GetCoreTiming` 11, `GetPixelEngine` 10, `GetXFStateManager` 9, shader managers about 30, `GetCommandProcessor` 8, `GetProcessorInterface` 5, `GetCustomResourceManager` 4, `GetSystemTimers` 3, `GetVideoInterface` 2, `GetVideoEvents` 2, `GetPPCState`, `GetFifoPlayer`, `GetFifoRecorder` 1 each, `IsDualCoreMode` | A small `Core::System` with the same getters that owns only the video objects plus the facades below |
| Guest memory | `Core/HW/Memmap.h` (7 VC, 1 SW backend) | `GetPointerForRange` 12, `CopyFromEmu` 6, `GetSpanForAddress` 2 | `Memory::MemoryManager` facade over the host's MEM1 pointer: mask to physical, bounds check, no MMU |
| Timing | `Core/CoreTiming.h` (5), `Core/HW/SystemTimers.h` (4) | `RegisterEvent`, `ScheduleEvent` (CPU and non-CPU thread), `ForceExceptionCheck`, `GetTargetHostTime`, `SleepUntil`, `UseSyncOnSkipIdle`, `GetTicksPerSecond`, `GetTicks` | Forward to the host scheduler (host-and-timing.md): "run this on the guest thread after N cycles", "guest tick to host time", "sleep until" |
| Interrupts and PI FIFO | `Core/HW/ProcessorInterface.h` (2), `Core/HW/MMIO.h` (2) | `SetInterrupt(cause, bool)`, `m_fifo_cpu_base/end/write_pointer` | Host keeps the PI FIFO registers and the interrupt cause/mask. `MMIO.h` reused as is |
| Pipe | `Core/HW/GPFifo.h` (2) | `GATHER_PIPE_SIZE`, the manager | Rewrite `GPFifo.cpp` (197 lines) against the facade: own 512-byte buffer (`GATHER_PIPE_EXTRA_SIZE`), no `PowerPCState`, no `JitInterface` |
| VI | `Core/HW/VideoInterface.h` (4) | `GetAspectRatio`, `GetTargetRefreshRateNumerator/Denominator`, `FakeVIUpdate` (FIFO player only) | Values from the host's VI HLE (B7) |
| CPU | `Core/PowerPC/PowerPC.h` (1, CommandProcessor) | `GetPPCState` for the gather pipe | Gone with the GPFifo rewrite |
| App state | `Core/Core.h` (6 VC, 1 D3D) | `GetState`, `IsRunning`, `IsUninitialized`, `AddOnStateChangedCallback`, `DisplayMessage`, `FrameUpdateOnCPUThread`, `GetIsThrottlerTempDisabled` | Stubs plus a "frame done" call into the host |
| Host UI | `Core/Host.h` (2) | `Host_RequestRenderWindowSize`, `Host_YieldToUI` | Two functions in the runner (SDL3 window) |
| Config | `Core/Config/GraphicsSettings.h` (9), `MainSettings.h` (8), `ConfigManager.h` (12), `SYSCONFSettings.h`, `FreeLookSettings.h`, `AchievementSettings.h`, `NetplaySettings.h` | `GFX_*` options; 20 `MAIN_*` options (sync GPU, OSD, movie dump, render window, emulation speed, rush and smooth presentation); `SYSCONF_WIDESCREEN`; `SConfig::GetGameID` 8 times | `GraphicsSettings.cpp` only needs `VideoConfig.h`, so it compiles as is. A short shim defines the `MAIN_*` and `SYSCONF_*` entries. `Common/Config` stays, so `config.ini` and `GP7E01.ini` layers keep working |
| Tools and extras | `Core/DolphinAnalytics.h` (8), `Core/FifoPlayer/FifoPlayer.h`, `FifoRecorder.h` (3), `Core/Movie.h` (2), `Core/NetPlay/NetPlayClient.h` (`NetPlayGolfUI.cpp`), `Core/Achievements/AchievementManager.h` (`OnScreenUI.cpp`), `Core/CPUThreadConfigCallback.h` | Reports, FIFO logs, movie OSD, golf UI, achievement OSD | No-op shims; leave `NetPlayGolfUI.cpp` out of the build. Achievements already use `rl_ach` |
| Other libraries | `InputCommon/.../ControllerInterface.h` (`Present.cpp`, aspect hint only), `UICommon/UICommon.h` (`FormatSize` in asset code) | | Stub or link the small parts |

Backends: D3D12 includes only `Core/System.h` (`D3D12VertexManager.cpp`, shader manager getters) and `Core/Config/ConfigManager.h` (`VideoBackend.cpp`). Vulkan: `Core/System.h` and `Core/Config/MainSettings.h` (`VKSwapChain.cpp`). D3D11: `System.h`, `Core.h`, two config headers **[Checked]**. The backends are nearly clean.

**Proof the shim approach works [Checked]:** `lib/ModernGekko` already builds `moderngekko_dolphin_video` (its `CMakeLists.txt` line 195): Dolphin's BP/XF memory and all shader generators, compiled without Core against `src/dolphin_shims/Core/Config/ConfigManager.h` and `src/dolphin_shims/Core/DolphinAnalytics.h`, with globals and logging stubbed in `src/gpu/dolphin_video_host.cpp`. Its sources are in `vendor/dolphin_legacy`, which holds the same files as `vendor/dolphin` (BPMemory, PixelShaderGen, VertexShaderGen and CommandProcessor compared byte for byte). Nothing in the MP7 runner uses it.

### 1.4 The thin interface

The shims above forward to one interface that the new host implements. Proposed shape (C++, in a new header, no Dolphin types):

```cpp
struct VideoHost {
  // Guest memory: MEM1 base and size; VideoCommon masks addresses itself.
  virtual u8* GuestRam() = 0;
  virtual u32 GuestRamSize() = 0;
  // Interrupts back to the guest (PI cause bits: CP, PE token, PE finish).
  virtual void SetInterrupt(u32 cause, bool on) = 0;
  // Run fn on the guest thread at the next safe point after `cycles`.
  virtual void ScheduleOnGuest(s64 cycles, void (*fn)(u64), u64 arg, bool from_gpu_thread) = 0;
  virtual void ForceSafePointCheck() = 0;
  virtual u64 GuestTicks() = 0;
  virtual u64 TicksPerSecond() = 0;
  virtual TimePoint HostTimeForTicks(u64 ticks) = 0;
  virtual void SleepUntil(TimePoint t) = 0;
  // VI values for the presenter.
  virtual float ViAspectRatio() = 0;
  virtual void ViRefreshRate(s64* num, s64* den) = 0;
  // Frame done (replaces Core::FrameUpdateOnCPUThread), window size request, OSD text.
  virtual void FrameDone() = 0;
  virtual void RequestWindowSize(int w, int h) = 0;
  virtual void ShowMessage(std::string_view text, u32 ms) = 0;
};
```

In the other direction the host calls a small `VideoCore` API: `Init(WindowSystemInfo, backend name)`, `PipeWrite(value, size)`, `PipeBusy()` (WPAR), CP/PE/PI-FIFO register `Read`/`Write` through `MMIO::Mapping`, `OutputXfb(addr, width, stride, height, ticks)`, `SaveScreenshot(path)`, `Shutdown()`. Graphics options keep coming from `Common/Config` layers as today.

## 2. GXRuntime's own GX path

- `GXRuntime/src/gx_recomp.c` and `gx_recomp_parser.c` (about 1,300 lines of C, GPL-3.0-or-later) turn a FIFO into normalized packets. They track CP vertex layouts, resolve display lists, arrays, textures, TLUTs and copy targets from guest memory, and keep XF matrices **[Checked]**. The drawing is in `graphics/gxcore` (about 2,500 lines, WGSL shaders on its Aurora fork, WebGPU) **[Checked]**.
- `gxcore.hpp` lists what it lacks as counters: indirect textures ignored, lighting ignored, TLUT textures, multi-texmap TEV, per-vertex texture matrices, logic op, depth copies partly **[Checked]**. Its README reports about 11 FPS in matches and macOS as the tested platform **[Checked]**. None of Dolphin's graphics options (scaling, MSAA, ubershaders, shader cache, D3D12) exist there.
- `GXRuntime/src/core/` is the CPU state, the interpreter and the memory access helpers. It is already the ABI that MP7's generated code uses (`cpu.h`), including the `external_write` hook that carries pipe stores **[Checked]**. That part is in use, but it is not a renderer.
- ModernGekko also has a native GX skeleton (`src/gpu/gx_command_processor.cpp`, 310 lines, and a `GpuBackend` interface with no real drawing) in `moderngekko_legacy` **[Checked]**.

**Verdict:** neither is a usable alternative for Phase 3. Both are reference: the GXRuntime parser shows which guest addresses a decoder must resolve, and its packet format could feed a later custom renderer (plan option 3). The Phase 0 trial of option 0 is still optional and isn't needed for this plan.

## 3. Step plan

Rule for all steps: **the current runner keeps building from the same files with the real Core.** The native build is a second set of CMake targets that compile the unchanged VideoCommon and backend sources with a shim include folder placed before `Source/Core`, the way `moderngekko_dolphin_video` does. Edits inside VideoCommon are a last resort; when one is needed it goes into `patches/dolphin-perf.patch` behind a define and must leave the Core build unchanged.

| # | Step | Size | Done when |
|---|---|---|---|
| G0 | List the exact symbol set the shims must supply: compile VideoCommon with an empty shim folder and record every missing name. Agree the `VideoHost` calls with host-and-timing.md (scheduler, interrupts, VI) | 2-3 days | List in this file; interface frozen |
| G1 | Shim headers and sources: `Core/System.h` (small class owning the video objects), `Memmap.h`, `CoreTiming.h`, `ProcessorInterface.h`, `SystemTimers.h`, `VideoInterface.h`, `Core.h`, `Host.h`, `MainSettings`/`SYSCONF` entries, no-op analytics, FIFO player and recorder, movie, achievements. Rewrite `GPFifo.cpp`. New target `mp7_videocommon` plus the **Null backend** | 1.5-2 weeks | Library links with no Core object files. A script checks the link map for `CoreTiming::`, `PowerPC::`, `HW::` and `Memory::MemoryManager` symbols from Core and finds none |
| G2 | `VideoCore` front: pipe write, PI FIFO registers, CP and PE register maps via the reused `MMIO::Mapping`, tokens and finish through `VideoHost`. A headless test program (`tests/`) that feeds byte streams | 1 week | The tests in section 4, T2, pass with the Null backend |
| G3 | First real backend: **Vulkan**, then D3D12. Vulkan first because the replay baselines already use it (`tools/replay_run.py` writes `backend=Vulkan`) and it also covers Linux. D3D12 includes only two Core headers, so it should follow within days. Window from SDL3 through `WindowSystemInfo`, as the runner does now | 1 week for both | The FIFO log player (T3) draws real frames on both |
| G4 | FIFO log player: a small program that loads a Dolphin `.dff` capture (memory updates plus FIFO bytes per frame), feeds it through `VideoCore`, and saves a PNG at every XFB output. It doesn't need Core's `FifoPlayer` | 3-4 days | Plays captures from T3 to the last frame |
| G5 | Connect to the native host (host-and-timing.md): pipe hook from `external_write`, WPAR, PI interrupt causes, `ScheduleOnGuest`, VI calling `OutputXfb`, 59.94 Hz pacing through `HostTimeForTicks`/`SleepUntil`, screenshot command for automation | 1-2 weeks | Boot to the title screen and into a board with no Core in the link |
| G6 | Parity: the test plan below, then performance. Fix differences | 1-2 weeks | Section 4 passes |

Total about 6-8 weeks of the 8-12 in Phase 3; G0 to G4 don't depend on the native host and can start now. Threading: keep dual core (GPU thread) as today, since that is what the speed numbers are based on. Single core (`RunGpuOnCpu`) must also work, because netplay in Phase 4 needs the deterministic GPU thread mode (`FifoManager::UpdateWantDeterminism`) **[Checked: code exists; netplay use assumed]**.

Things the host must provide for MP7 that are easy to miss (from Phase 0):

- PI FIFO base, end and write pointer, with wrap, and readable by `GXEndDisplayList` and `__GXSaveCPUFifoAux`. Without these the 23 `GXBeginDisplayList` sites break, and `w05dll` copies garbage with `memcpy`.
- Pipe bytes flushed in order (32-byte bursts, partial bursts at list end) with other guest stores (a display list is read back by the CPU right after `GXEndDisplayList`).
- PE token and finish interrupts delivered at guest safe points, or `Hu3DExec` waits for ever.
- CP FIFO high-watermark interrupt, or the guest may overrun the FIFO when the GPU thread falls behind (the assert in `GatherPipeBursted`) **[Assumed: not seen with MP7 today]**.

### 3.1 Status, 2026-12-14

G0 to G2 are done in `tools/gp7video/`; G3 is done for headless start-up only (no picture checked yet, because G4 is skipped). Results of G0, beyond section 1.3:

- Shim headers: the 20 under `tools/gp7video/shim/` (Core, InputCommon and UICommon names). Each must also include what the real header pulled in for VideoCommon: `VideoCommon/XFMemory.h` (FifoDataFile.h), `Common/Swap.h` and `Common/MathUtil.h` (Memmap.h), `Common/Analytics.h` (DolphinAnalytics.h, which also needs `BaseBuilder()` and `Send()`).
- Core files compiled again unchanged: `Core/HW/MMIO.cpp` and `Core/Config/GraphicsSettings.cpp`, `FreeLookSettings.cpp`, `NetplaySettings.cpp`. `VideoCommon/NetPlayGolfUI.cpp` is left out (stubbed).
- Names defined by the bridge: `IsPlayingBackFifologWithBrokenEFBCopies`, `g_controller_interface`, `UICommon::FormatSize`, the 22 `MAIN_*` and one `SYSCONF_*` entry (same sections and keys as Dolphin), `CPUThreadConfigCallback`.
- The library creates Dolphin's log manager when none exists (Vulkan logs during start-up) and keeps it to the end of the process.
- Windows links `dxguid.lib` and `runtimeobject.lib`, which Dolphin gets through inputcommon and the UI.
- `HAS_OPENGL` is removed, so OpenGL and Software aren't built; Null, Vulkan, D3D12 and D3D11 are.

## 4. Test plan with no person

Graphics changes nothing in guest RAM except display lists built through the pipe and the PE/CP registers, so tests compare pictures and RAM separately. **Ask the owner first** for any step that runs the game or records captures (HANDOFF: no recordings without asking; builds need the owner's OK).

- **T1 Link check (each build).** A script reads the linker map of the native targets and fails if any Core object or symbol (`CoreTiming`, `PowerPC`, `HW`, `Memory::MemoryManager`, `Core::System` from Core) is in it.
- **T2 Unit streams (each build, seconds).** Hand-written FIFO byte streams through `VideoCore` with the Null backend: BP token and finish raise the right PI causes once; `CALL_DL` reads from guest RAM; PI write pointer wraps at end; unlinked GP writes land in RAM byte-exact (the `GXBeginDisplayList` case); WPAR busy bit; register reads of CP read pointer and PE token. Model on `lib/ModernGekko/tests/gx_commands_test.cpp`.
- **T3 FIFO log replays (nightly, minutes).** Once, with the owner's OK: add a `--record-fifo <frames>` option to the current runner (Core's `FifoRecorder` is already called from `OpcodeDecoding.cpp` and `BPStructs.cpp`), and record short captures with a screenshot of the same frames: boot logos, title, file select, one board, a THP movie, `SnapShotModelDraw`, the 9 DOL display-list builders and the `w05dll` board, about ten minigames from `run_coverage_batch.py`'s list, 16:9 with native overlays. Keep them under `work/` (game data, never in Git). The G4 player replays them in the native build and compares each PNG with the reference: exact match with the same backend, resolution and synchronous shader compilation; otherwise a per-pixel tolerance and a report of the worst tiles. This tests the renderer alone, with no timing differences.
- **T4 Scripted game runs (before merge).** `tools/replay_run.py run` on both runners with the same script, then `replay_run.py compare`. Its screenshots are taken by video field (`tools/mp7_replay.cpp`, `SaveScreenshot` at `shot.field`), and it also compares RAM checkpoints. With a new scheduler the guest may run a few fields apart, so treat a RAM difference as a host-timing question and judge pictures with a tolerance, matching each picture to the nearest reference frame.
- **T5 Broad coverage (before release).** `tools/run_coverage_batch.py` on the native host for all 120 entries, compared with `work/native-test/batch`. Its pictures are timed by `present_count`, not frame-exact, so check: same result column (finished, stuck, time limit), no black or frozen pictures (frame-to-frame hash), and a loose image-similarity score per entry.
- **T6 Special cases.** CPU-drawn XFB: make the disc HLE return an error so the disc error screen shows, and compare the picture. Display lists: hash the list buffers of the 23 sites in RAM on both runners. Widescreen patch set in 16:9. Every graphics option the launcher exposes (scale, MSAA/SSAA, anisotropy, ubershaders, shader cache) loads and changes the picture.
- **T7 Speed.** Fields per second from `control/status.txt` over 60 s in the slowest boards and minigames, against the current runner on the same PC. Exit criterion from the plan: at or above Phase 1.

## 5. Risks

1. **`Core::System` is a hub, not a header.** The shim must match the getters exactly and own the video objects. Any upstream change to VideoCommon can break the shim build without breaking the current runner. Mitigation: build both targets in CI from the start.
2. **Sync with the guest.** Tokens, finish and CP interrupts depend on CoreTiming events with a forced 500-cycle delay in single core, and on `ForceExceptionCheck`. Wrong delivery gives hangs in `GXDrawDone`/`Hu3DExec` or timing changes in music and pacing. This is shared with host-and-timing.md and is the most likely source of bugs.
3. **Frame pacing.** The presenter calls `GetTargetHostTime` and `SleepUntil`. The 59.94 Hz lock and the fix for speed-ups at high refresh rates (recent commits) must be rebuilt on the host pacer.
4. **Config entries outside graphics.** `MainSettings.cpp` pulls in audio, EXI and achievements, so the 20 `MAIN_*` entries must be redefined in the shim with the same section and key names, or the launcher's settings stop applying without an error.
5. **CPU-drawn XFB** relies on the texture cache hash noticing CPU writes. Checked in code only.
6. **Build size.** VideoCommon is about 45,000 lines plus its externals (glslang, imgui, implot, spng, xxhash, tinygltf). Builds need the owner's OK, so the order above puts the cheap link check (G1 with the Null backend) first.
