# Phase 3: GP7Runtime host core and timing

Design for the part of GP7Runtime that replaces Dolphin's `Core`, `PowerPC` and `CoreTiming`: guest memory, dispatcher, scheduler, interrupts, time, VI pacing, savestates and the move of the Phase 2 host handlers. Graphics and audio mixing are out of scope; only their timing and interface needs are listed.

Status: design only, written 2026-12-14 from reading the source. Nothing was built or run. Marks used below:

- **[checked: X]** read in source file or function X, or in a log under `work/native-test`.
- **[assumed]** not verified; each one is a check to do in the step that depends on it.

Source paths are shortened: `SR/` = `lib/ModernGekko/vendor/dolphin/Source/Core/Core/PowerPC/StaticRecomp/`, `GXR/` = `lib/ModernGekko/vendor/dolphin/GXRuntime/`, `DR/` = `lib/ModernGekko/vendor/dolphin/DolRecomp/src/`.

## 1. What the recompiled code needs from the host today

### 1.1 The contract the generated code already has

The main module and the overlay library talk to the host only through `CPUState` and a few exported symbols. Nothing in the generated code names Dolphin. **[checked: `GXR/include/core/cpu.h`, `SR/StaticRecompABI.h`, `SR/StaticRecompOverlayABI.h`]**

| Need | How it reaches the host |
|---|---|
| Guest RAM | `cpu->ram`, `cpu->ram_size`. `get_ram_ptr` maps `0x80000000+` and `0xC0000000+` (bit 30 masked) straight to `ram`; also `0x90000000+` to `exram` (unused, GameCube) **[checked: `get_ram_ptr`]** |
| Everything else (MMIO, physical addresses, ARAM window) | `cpu->external_read` / `external_write` (1, 2, 4, 8 bytes) **[checked: `mem_read*`/`mem_write*`]** |
| Real-mode code (exception vectors, `Config24MB`) | Physical addresses such as `0x000000C0` miss `get_ram_ptr` and go to `external_read`, which today goes to Dolphin's MMU with translation off **[checked: `get_ram_ptr`, `HookExternalRead`]** |
| Locked cache `0xE0000000` (THP decoder) | `external_pointer` returns a host pointer into a 16 KB buffer **[checked: `HookExternalPointer`]** |
| SPRs not in `CPUState` (DEC, WPAR, HID0, DMAU/DMAL, BATs, MMCR/PMC) | `spr_read` / `spr_write` **[checked: `HookSPRRead`, `HookSPRWrite`]** |
| `dcbf`/`dcbst`/`dcbi`/`icbi` | `cache_control`; with `STATICRECOMP_NATIVE_SPR=1` the leftovers go through `instruction_fallback` fast paths **[checked: `HookCacheControl`, `HookInstructionFallback`]** |
| Time base | `cpu->timebase`, read by native `mftb` (`ppc_mftb`) **[checked: `cpu.c`]** |
| Cycle charge | Each block subtracts its cost from `cpu->downcount`; the host must read and zero it after each dispatch **[checked: `DR/backend/emitter.c` "ctx->downcount -= ", `StaticRecompCore::Run`]** |
| Host handlers | `ppc_set_hle_hook` installs `ppc_hle_hook(cpu, address)`, asked at every address of `config/hle_functions.txt` **[checked: `cpu.c`, `emit_hook`]** |
| Exceptions raised by code (`sc`, FP unavailable, program, DSI, alignment) | Generated code calls `ppc_take_exception` itself: sets SRR0/SRR1/MSR and `pc` = vector, then returns **[checked: `GXR/src/core/cpu_exception.c`, `emitter.c` "if (ctx->exception) return"]** |

The low-memory exception vectors (`0x500`, `0x900`, `0xC00`, ...) are native code in the overlay library, entered at their physical address with MSR.IR and MSR.DR clear **[checked: `HANDOFF.md`, `REAL_MODE_CODE` in `tools/build_overlays.py`]**. So delivering an interrupt is only "set SRR0/SRR1/MSR, set `pc` to the vector, dispatch". No interpreter is needed for it.

### 1.2 The dispatcher and its exit points

`StaticRecompCore::Run` **[checked: `SR/StaticRecompCore_Run.cpp`]**:

1. `core_timing.Advance()` once per slice (at most 20,000 cycles, `MAX_SLICE_LENGTH` in `CoreTiming.cpp`), which runs due events and then `CheckExternalExceptions` **[checked]**.
2. `SyncIn` copies Dolphin's `PowerPCState` into `m_guest` and reloads the time base.
3. A burst: `m_overlays.Dispatch(&m_guest, pc)`, else `m_module->dispatch(&m_guest, pc)`, else a miss (JIT, or exit code 4 with `--no-fallback`). After each dispatch: flush `downcount` into Dolphin's downcount (at least 1 cycle), advance the time base by `cycles / 12`, idle check, then leave the burst if a synchronous exception was raised by a hook, if an external interrupt is pending right after an `mtmsr` that set EE, or if the slice is used up.
4. `SyncOut`, then Dolphin delivers exceptions.

A single `dispatch()` call returns to the host when **[checked: `DR/backend/emitter.c`]**:

- a backward branch inside a chunk finds `downcount <= -256` (`DOLRECOMP_C_LOOP_CYCLE_BUDGET`);
- a cross-chunk call is deeper than 24 (`DOLRECOMP_C_MAX_CALL_DEPTH`), or its callee stopped early;
- `bctr`, `blr` to an unknown target, or the end of the chunk;
- an exception was taken;
- a host handler returned true.

So one dispatch is bounded at roughly 256 cycles plus straight-line code. That is the natural safe point: the new host can check events and interrupts after every dispatch, with no generated-code change.

### 1.3 Time, decrementer, idle

- **Time base:** Dolphin owns it and derives it from guest cycles: `TB = start_value + (ticks - start_ticks) / 12` **[checked: `SystemTimers::GetFakeTimeBase`, `TIMER_RATIO = 12`]**. The start value is the emulated RTC (seconds since 2000) × 40.5 MHz **[checked: `SystemTimersManager::Init`]**. So it is already guest time, not host time; throttling keeps it near wall time.
- **Decrementer:** writing DEC schedules a CoreTiming event at `value × 12` cycles; reading computes it from ticks; the event sets DEC to `0xFFFFFFFF` and raises `EXCEPTION_DECREMENTER` **[checked: `DecrementerSet`, `GetFakeDecrementer`, `DecrementerCallback`]**. The game uses DEC only through `PPCMtdec` in the alarm code **[checked: `docs/phase0/hardware-access.md` section 5]**.
- **Interrupt delivery:** external interrupts and the decrementer are delivered by Dolphin at slice start or after an `mtmsr` that set EE, and only with MSR.EE set **[checked: `Run`, `CoreTiming::Advance`]**.
- **Idle:** when `pc == StaticRecompIdlePC` (`0x800A5248`, the spin in `SelectThread`, written by `mp7_prepare.cpp` `DetectSdkIdlePc`), `CoreTiming::Idle()` drops the rest of the slice and, with `SyncOnSkipIdle = True`, waits for the GPU first **[checked: `Run`, `CoreTiming.cpp` `Idle`, `config/GameSettings/GP7E01.ini`]**. The idle-priority loading and movie threads are ordinary guest threads, so they still run; the loop is only reached when no thread is ready **[assumed: from the loop's shape, `lwz rX,(r13)`, `cmpwi rX,0`, branch back]**.
- **Threads and `HuPrc` processes** need no host help: `OSLoadContext`, `gcsetjmp`/`gclongjmp` and the scheduler are recompiled guest code **[checked: no OS thread function in `config/hle_functions.txt`; plan 1b]**.

### 1.4 Dolphin hardware still in use with `--native-io all`

From the handlers in `tools/mp7_hle_*.cpp` and the register table in `docs/phase0/hardware-access.md`. No log of a `--native-io all` run exists; the batch logs under `work/native-test` used `disc,pad,time` (127 runs with `[hle]` lines for DVDLowRead, PADRead, SIInit and settings read only) **[checked: logs]**.

| Device | Still used for | Source |
|---|---|---|
| PI `0xCC003000` | Interrupt cause and mask for every interrupt; the disc handler raises `INT_CAUSE_DI`; B+X+Start uses `ResetButton_Tap`; GX FIFO base/end/write pointer (`GXSetCPUFifo`, `GXEndDisplayList`) | **[checked: `mp7_hle_disc.cpp` `OnCommandDone`, `mp7_hle_pad.cpp`, hardware table]** |
| VI `0xCC002000` | All of it: `VIInit`/`VIConfigure`, the retrace interrupt (handler `fn_800ACB9C`, which runs `PadReadVSync` and so the sound and mic periodic work), XFB address, half-line event every `GetTicksPerHalfLine` | **[checked: `SystemTimers::VICallback`; VI functions are hook points in `hle_functions.txt` but have no handler]** |
| MI `0xCC004000` | `__OSInitMemoryProtection` writes at boot; GX memory metrics never run | **[checked: hardware table]** |
| DSP/AI/AR `0xCC005000`, AI `0xCC006C00` | Everything audio: AX ucode HLE, mailboxes, ARAM DMA and its interrupt, AI DMA (the 5 ms MusyX tick `msmSysServer`), AI init writes | **[checked: hardware table; `AudioDMACallback`]** |
| GX gather pipe / CP / PE | Pipe stores at `0xCC008000` go to `GPFifo`; CP FIFO, watermarks, PE token and finish interrupts; `GXDrawDone` every frame | **[checked: `HookExternalWrite`, hardware table]** |
| DI `0xCC006000` | Writes from `DVDInit`; `DVDLowReset` (handler returns false); 1 of 330 `__DVDInterruptHandler` calls not replaced, so the guest reads DI registers once | **[checked: `LowReset`, `m701.log` "329 of 330"]** |
| EXI `0xCC006800` | `EXIInit` probes; slot B card probe; slot A card only when it isn't a GCI folder; mic only when slot B isn't the mic. With card, mic and time on, I expect only init and probe traffic | **[assumed: no run]** |
| SI `0xCC006400` | Only in netplay (`UseSerialInterface()`), and the remaining `SIInterruptHandler`/`SITransfer` hook points that have no handler | **[checked: `mp7_hle_pad.cpp`]** |
| Boot | Dolphin's emulated IPL: low-memory globals, FST copied to RAM (the disc handler reads it from `0x80000038`), TB from RTC, DEC start | **[checked: `mp7_hle_disc.cpp` `kFstAddress`; `SystemTimersManager::Init`]** |
| SRAM | `system.GetSRAM()`, saved by Dolphin as `{user}/GC/SRAM.raw` | **[checked: `mp7_hle_time.cpp`, `CommonPaths.h` `GC_SRAM`]** |

## 2. What GXRuntime already provides

| File | What it is | Fit for GP7Runtime |
|---|---|---|
| `core/cpu.c`, `cpu_exception.c` | CPU semantics, FP, `psq`, `rfi`, `dcbz_l`, `ppc_hle_hook` | **Already in use**: compiled into both libraries; `cpu_exception.c` is linked into the Dolphin core **[checked: `lib/ModernGekko/CMakeLists.txt` `moderngekko_gxruntime_core`]**. Keep as is |
| `guest_memory.c` | A VM window at `0x7E000000` (32 MB) plus locked cache, and resource resolvers for the Aurora renderer | Not MEM1; built for another game's layout **[checked: `DOL_DEFAULT_VM_BASE`]**. Don't use |
| `mmio_bus.c` (85 lines) | Up to 32 regions, linear search | Usable, trivial |
| `interrupts.c` (133 lines) | PI cause/mask, VI DI0 status bit, PE finish ack | Partial: no other VI interrupts, no FIFO registers, no reset switch timing |
| `event_clock.c` (143 lines) | 32 fixed slots, abstract "work units", deterministic ties, no payload | Usable idea; too small and has no per-event data or save support |
| `vi_clock.c` (73 lines) | Retrace every N work units, integer `refresh_hz` (default 60) | Can't express 59.94 Hz; ignores VI registers. Don't use |
| `boot.c` (86 lines) | Low-memory globals (clocks, arena, console type) | Useful as a checklist; Dolphin's BS2 emulation sets more (FST, disc ID, debugger fields) **[assumed]** |
| `loader.c` | DOL loader | Usable; `mp7_hle_restart.cpp` already has its own |
| `savestate.c` | File with CPU registers plus named memory regions | Usable as the container |
| `di.c`, `exi.c`, `si.c`, `audio_dma.c`, `aram.c` | Register models with callbacks, timed in work units | Reference only; Phase 2 replaced these at function level |
| `hle/` | DVD, CARD, input for StrikersRecomp; callback queue that fakes LR `0x7FFF0000` | Different design from `mp7_hle_*`; its card is its own container, not GCI files **[checked: `memory_card.h`]**. Don't use |
| `platform.c`, `headless_backend.c` | Ops table shaped for the Aurora renderer; a recording no-op backend | Conflicts with the VideoCommon plan. Copy the headless idea only |

How complete and tested: 41 unit tests in `GXR/tests/runtime_tests.c`, all headless. The README reports macOS as the tested host and about 11 FPS in matches, with StrikersRecomp as its only user **[checked: `README.md`]**. There is **no dispatcher loop, no decrementer, no external-interrupt delivery, no throttle, no overlay or SMC handling** in GXRuntime; those live in its game frontend **[checked: grep of `GXR/src`]**.

**Verdict:** build GP7Runtime new, in C++, next to the existing `SR/` code, keeping GXRuntime's CPU files unchanged and borrowing `savestate.c` and `mmio_bus.c`. Most of what GP7Runtime needs (the dispatcher, SMC checks, overlays, coverage) already exists in `SR/` and is nearly Dolphin-free: `StaticRecompOverlays.cpp` needs only `Common/FileUtil.h` **[checked: includes]**. Licence: GXRuntime is GPL-3.0-or-later, Dolphin GPL-2.0-or-later, this repository GPL-3.0 **[checked: `LICENSE`]**, so reuse is allowed.

## 3. GP7Runtime core design

### 3.1 Memory

- One allocation: MEM1 24 MB (`cpu->ram`), locked cache 16 KB, ARAM 16 MB (owned by the audio part, reached by DMA only).
- `external_read/write` decode, in this order: gather pipe page `0xCC008000` (fast path, as `HookExternalWrite` does today); physical RAM `0x00000000`-`0x017FFFFF` (real-mode code); MMIO `0xCC000000`/`0x0C000000` through a region table; anything else logs once and reads 0. Translation is fixed: the game's BATs map 24 MB at `0x80000000`/`0xC0000000` **[assumed: `Config24MB` is the one used; check the BAT writes in a run]**.
- No MMU emulation, no page tables (`tlbie` unused **[checked: hardware-access.md section 5]**).
- `dcbz` really clears (generated code does it); `dcbf/dcbst/dcbi` are no-ops except for SMC; `icbi` marks the chunk unverified (port of `OnICacheInvalidate`).

### 3.2 Scheduler and clock

- **One clock: guest cycles at 486 MHz**, a `u64`. `TB = tb_start + cycles / 12` with the remainder kept, exactly as `AdvanceGuestTimebase` does now. `tb_start` = RTC seconds since 2000 × 40,500,000, or a fixed value in test and replay runs.
- **Event queue:** binary heap of `{deadline, sequence, id, payload}`. `id` is an enum (VI half-line or field, DEC, disc done, AI DMA, ARAM DMA, DSP mail, reset switch, card write done, PE). Ties go by insertion sequence. No function pointers in the queue, so it can be saved.
- **Main loop** (single host thread):

```
loop:
  run_events_due(now)                  // may set PI cause bits or the DEC flag
  if MSR.EE and (pi_cause & pi_mask): take 0x500
  elif MSR.EE and dec_pending:        take 0x900
  dispatch(pc)                         // overlays first, then main module
  now += max(1, -cpu.downcount); cpu.downcount = 0; update TB
  if pc == idle_pc: now = next_deadline (after the GPU has caught up)
  if quit or stop requested: break
```

- Priority external > performance monitor (unused) > decrementer, as Dolphin's `CheckExternalExceptions` **[checked: `PowerPC_Exceptions.cpp`]**.
- Interrupts can be taken after any dispatch, so latency drops from up to 20,000 cycles to about 256. That is closer to hardware but is a timing change; see risks.
- Host handler calls keep their 100-cycle charge (`CYCLES_PER_CALL` in `StaticRecompHle.cpp`).
- Host threads (disc file reads, mic capture) never touch guest state; results are copied in by a scheduled event on the CPU thread, as `OnCommandDone` already does.

### 3.3 Interrupt controller (PI)

Native PI model: cause, mask, reset switch (pressed state plus a release event, as Dolphin's `ToggleResetButton`), FIFO base/end/write pointer registers for the gather pipe. Sources call `pi.set(cause, bool)`. `__OSDispatchInterrupt` stays guest code and reads these registers through MMIO, so no OS-level interrupt code is replaced **[checked: it reads PI and MI per hardware table]**.

### 3.4 VI and pacing at 59.94 Hz

- VI model: the register file, the four display interrupts (DI0-DI3 line compare), retrace count, current line (`VIGetCurrentLine` reads it), XFB address handed to the renderer.
- Timing from the registers as Dolphin does (half-line events). For NTSC 480i the field is 486,000,000 × 1001 / 60,000 = **8,108,100 cycles** (675,675 TB ticks) **[assumed: equal to Dolphin's register-derived `GetTicksPerField` for this game's VI setup; check in step 3 by logging both]**.
- **Throttle:** at each field, sleep until `wall_start + guest_cycles / 486 MHz`, with a high-resolution timer as `PrecisionFrameTiming` does. If the host falls more than a few fields behind, re-anchor instead of running fast (no catch-up bursts; the "speed up" bug in commit `2d99992` came from that kind of drift **[assumed]**).
- Presentation is separate from guest time: the renderer shows the latest XFB at the display's own rate; audio corrects drift by resampling, never by changing guest speed.
- `--unthrottled` for tests and the batch.

### 3.5 Other devices the core must carry (minimal, so headless runs work)

| Device | Minimal model in the core | Full model belongs to |
|---|---|---|
| MI | Accept writes, never interrupt | Core |
| DI, EXI, SI | Registers that read "idle, nothing attached" and complete at once | Core (Phase 2 handlers do the real work) |
| Gather pipe, CP, PE | 32-byte bursts written to the FIFO in guest RAM at the PI write pointer (wrap at end), WPAR "not empty" bit, a consumer callback; null consumer moves the read pointer to the write pointer and raises PE token/finish on the BP writes that request them | Graphics workstream replaces the consumer |
| DSP, AI, ARAM | AI DMA event at the programmed rate; ARAM DMA as `memcpy` plus timed interrupt; null AX answers each command-list mail with "done" | Audio workstream (AX HLE port) |

The null AX path is the riskiest stub: MusyX may wait on specific mail values **[assumed]**.

### 3.6 Savestates

Everything is guest memory, `CPUState` and host state that can be listed, because the dispatcher model keeps no guest frames on the host stack **[checked: plan B1, emitter returns to the host]**. A state is: CPU registers (`dol_savestate_*` POD prefix), MEM1, ARAM, locked cache, clock and TB start, DEC, event queue, PI/VI/DI/EXI/SI/MI registers, FIFO state, and each handler's own state.

Rules this sets now:

- Save only at a dispatch boundary on the CPU thread, after `cpu->downcount` is flushed and `dolrecomp_call_depth` is 0.
- Pending host work must finish first: the disc `std::future` (`mp7_hle_disc.cpp`), a card write retry (`Store` sleeps 20 ms per try on the CPU thread **[checked]**), mic capture buffers. Each handler gets `Save(Writer&)`/`Load(Reader&)`.
- Chunk verification state is not saved; all chunks become unverified on load. The overlay mapping is rebuilt from the module list at `0x800030C8` **[checked: `HANDOFF.md`, `StaticRecompOverlays`]**, but its "keep until something else loads there" rule needs the last mapping saved too.
- Old Dolphin savestates can't load (as the plan already says).

### 3.7 Moving the host handlers

Step one is a seam: handlers take `mp7::host::Host&` instead of `Core::System&`. `Host` is a small interface with two implementations, one on Dolphin and one on GP7Runtime. `StaticRecompHle` (registry, `Call`, stats) moves into it unchanged except for `Core::System::GetInstance()`.

| File | Dolphin dependency today **[checked: includes and calls]** | Replacement in `Host` |
|---|---|---|
| all | `Core::System&` argument; `Common::swap16/32` | `Host&`; `std::byteswap` or keep `Common` (VideoCommon needs it anyway) |
| `mp7_hle_restart.cpp` | `StaticRecompHle::OnExecutableReloaded` | `host.ExecutableReloaded()` (marks main-module chunks unverified) |
| `mp7_hle_disc.cpp` | `CoreTiming` `RegisterEvent`/`ScheduleEvent`/`RemoveAllEvents`/`GetTicks`; `SystemTimers::GetTicksPerSecond`; `ProcessorInterface::SetInterrupt(INT_CAUSE_DI)`; `Memory::GetRAM`; `DVDMath` | `host.Now()`, `host.CyclesPerSecond()`, `host.Schedule(Event::Disc, delay)`, `host.Cancel`, `host.SetInterrupt(Cause::DI, bool)`, `cpu->ram`; copy `DVDMath` (pure functions) into `tools/` |
| `mp7_hle_card.cpp` | `Config` `SESSION_SAVE_DATA_WRITABLE`, `MAIN_MEMORY_CARD_SIZE`, `SESSION_GCI_FOLDER_CURRENT_GAME_ONLY`, `GetInfoForEXIDevice(Slot::A)`; `CEXIMemoryCard::GetGCIFolderPath` (with Movie); `SRAM.settings_ex.flash_id`; `Memcard::GCIFile`, `Header`, `GCMemcardUtils`; `File::*`, `Common::DoFileSearch`, `IOFile` | `host.Settings()` struct filled from `config.ini` (writable, card size, current-game-only, slot A type); `host.GciFolder()` = the folder `GetGCIFolderPath` returns now, under `{data}/GC` **[assumed: exact subfolder not re-checked]**; flash ID from the native SRAM; move `GCIFile`/`Header` and checksum code into a small `gp7_memcard` library that needs only `Common` (copied, GPL-2.0+); `std::filesystem` for files |
| `mp7_hle_pad.cpp` | `Config` `MAIN_INPUT_BACKGROUND_INPUT`, `MAIN_LOCK_CURSOR`; `Core::UpdateInputGate`; `g_controller_interface`; `Pad::GetStatus`, `Pad::Rumble`; `Movie::HandleMoviePadStatus`; `NetPlay::IsNetPlayRunning`; `SerialInterface::ChangeDevice`; `ProcessorInterface::ResetButton_Tap`; `CoreTiming::GetTicks` | `host.Pads()`: `Poll(port)` → `GCPadStatus`, `Rumble(port, bool)`, `Connected(port)`; Dolphin side keeps today's calls; native side is SDL3 with the runner's auto-binding and `GCPadNew.ini` mapping; `host.TapResetButton()`; `host.Netplay()` false in GP7 until Phase 4; replay input feeds `Pads()` |
| `mp7_hle_mic.cpp` | `CubebUtils::GetContext`, `CoInitSyncWorker`, cubeb; `Config MAIN_SLOT_B`; `Pad::GetMicButton`; `CoreTiming::GetTicks` | `host.Mic()`: `Start`, `Take(now, rate)`, `Button()`; native side is SDL3 capture; `MP7_MIC_TEST_WAV` keeps working through a file source |
| `mp7_hle_time.cpp` | `system.GetSRAM()` | `host.Sram()`: native SRAM kept in `{user}/GC/SRAM.raw`, same layout, so settings carry over |
| `StaticRecompHle.cpp` | `Core::System::GetInstance()`, `g_static_recomp_core` | `Host*` given at `Attach` |

### 3.8 Both hosts side by side

- **Default stays Dolphin.** The new host is opt-in: `--host native` on `MP7RecompRunner` (and `host=native` in `config.ini`), or a separate `MP7Native` executable while the runner still links Dolphin. RecompLauncher, setup and packaging don't change until the owner switches the default.
- **Same binaries on both:** the main module, the overlay library and their ABIs don't change, so one setup serves both hosts. `ppc_hle_hook`, `staticrecomp_get_module` and the overlay ABI are the only contracts.
- **Same handlers on both** through `Host` (3.7). Netplay, achievements, mods and automation stay on the Dolphin host until Phase 4.
- **The game stays playable at every step** because each step either changes nothing on the Dolphin host (checked by the batch) or adds to the opt-in host only. The native host runs headless until the graphics and audio workstreams plug into its FIFO consumer and audio sink.
- Rejected: running the new scheduler inside Dolphin with Dolphin's devices attached. It would mean driving Dolphin's `CoreTiming` and PI from outside, which is the hardest part of Dolphin to separate, and the code would be thrown away.

## 4. Steps, sizes and tests

Sizes are working days for one person, rough. Every test runs without a person: scripted runs with `--start-at`, `--start-players 0`, `--no-fallback`, `--headless`, and comparisons with the Dolphin host. Builds need the owner's OK first (`HANDOFF.md`).

| # | Step | Size | Test |
|---|---|---|---|
| 1 | `Host` seam: interface, Dolphin implementation, port the 6 handler files and `StaticRecompHle`. No behaviour change | 4-5 | `run_coverage_batch.py --native-io all` on the Dolphin host before and after: same `summary.csv` results and the same `[hle] x of y` counts per entry within run-to-run noise; unit tests of each handler against a fake `Host` (recorded guest memory in, expected memory and events out) |
| 2 | `gp7_memcard` and settings: move GCI/header code out of `Core`, settings struct from `config.ini`, native SRAM file | 3-4 | Unit tests on synthetic GCI files: load, write, rename, checksums equal to Dolphin's `GCMemcard` on the same bytes; read-only folder case; the Dolphin host batch with `card` still passes |
| 3 | Core library: memory decode, dispatcher loop with overlays, SMC verify, scheduler, TB, DEC, exception delivery, idle skip, SPR and cache hooks | 10-12 | Unit tests with a hand-written fake module (C functions as chunks): DEC fires at `value × 12` cycles, TB arithmetic equals `GetFakeTimeBase`, event order is deterministic, interrupts wait for MSR.EE, idle skip jumps to the next deadline, physical and uncached aliases hit the same bytes, `icbi` resets a chunk |
| 4 | Minimal devices (3.3-3.5): PI, VI timing, MI/DI/EXI/SI stubs, gather pipe and null GX consumer, AI/ARAM timing and null AX | 10-15 | Headless boot to the main menu on the native host: same overlay link sequence (`[overlays] ... linked`) and same set of disc reads (file, offset, length) as a Dolphin-host run of the same start; VI fields per guest second = 59.94 ± 0.01; no miss (exit 0) |
| 5 | Boot and runner: DOL load, low-memory globals and FST like Dolphin's emulated IPL, TB start, `--host native`, `--start-at`, coverage report, exit codes 3-5 | 5-7 | Compare low memory `0x80000000`-`0x80003100` after boot with a dump from the Dolphin host (list every difference and explain it); `run_coverage_batch.py --host native` (new option) over all 120 entries, headless and unthrottled: `native=yes`, exit 0, minigames finish, wrong-entry check passes, same as the Dolphin batch |
| 6 | Pacing (3.4) | 2-3 | 60-second throttled run: fields counted against wall clock, drift under 1 ms per minute, no catch-up burst after an artificial 200 ms stall |
| 7 | Savestates (3.6) | 5-7 | Headless: save at field N, run to N+600 and hash MEM1; load, run to N+600 again, hashes equal. Two runs from the same state with the same replay script give equal hashes at every hashed field (`mp7_replay` machinery). Save during a disc read and during a card write |
| 8 | Graphics and audio plug-in points (FIFO consumer, XFB present, audio sink, AX mail) handed to those workstreams | 2-3 for the interfaces | Their own plans; the core keeps steps 4-7 passing with the null consumers |
| 9 | Owner's play test against `dist/MP7Recomp-hybrid-2026-12-13`, then switch the default and drop Dolphin `Core` from the link (Phase 3 exit) | — | Full batch on both hosts, owner play test, `verify_clean_repo.py`, packaging run |

About 45-60 working days for steps 1-8 of this part. That fits inside the plan's 8-12 weeks for Phase 3 only if graphics and audio run in parallel.

Comparisons between hosts are by outcome and by order of events, not by RAM hashes: interrupt timing differs between the hosts, and random seeds come from the time base **[assumed]**, so the computer players will diverge. Exact RAM comparison is used only within one host (step 7).

## 5. Biggest risks

1. **Timing the game depends on.** Disc delays already proved to matter (1,566 reads instead of 337 without them **[checked: `HANDOFF.md`]**). Interrupt latency, VI line timing, AI DMA period and PE finish timing all change in the new host. Mitigation: model timing from Dolphin's formulas first, and log event times on both hosts for the same start so differences are visible.
2. **Null audio and graphics stubs.** MusyX and `GXDrawDone` wait on the DSP and on PE. A wrong stub hangs the game in ways that look like core bugs. Mitigation: step 4 tests boot and every batch entry headless before any real renderer or mixer exists.
3. **Boot state.** Dolphin's emulated IPL sets low memory, the FST and the SRAM in ways not fully listed **[assumed]**. Mitigation: the low-memory dump comparison in step 5.
4. **Real-mode and BAT assumptions.** Physical accesses from the exception vectors go to Dolphin's MMU today; the new decode must cover all of them. Mitigation: log every unmapped external access with its PC, and fail the batch on any.
5. **Determinism holes** for savestates and later netplay: host threads (disc, mic), the 20 ms sleep in the card write path, and wall-clock use in handlers. Mitigation: all results enter through scheduled events; step 7 tests cover reads and writes in flight.
6. **Two hosts to maintain** until the switch. Mitigation: one handler code base behind `Host`, and both hosts in the batch script.
7. Addresses are revision 1 only, as in Phase 2.
