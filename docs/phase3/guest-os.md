# Phase 3: the guest OS side (threads, processes, interrupts, time)

Date: 2026-12-14. Disc: GP7E01 revision 1. Read-only survey for the host design in [`host-and-timing.md`](host-and-timing.md).

**Sources.** The decomp's `symbols.txt` is not in this checkout, so names below come from the code's shape and the SDK's known layout, cross-checked against the names already in `docs/phase0` and `config/hle_functions.txt`. Marks:

- **[checked]**: read in the disassembly comments of the generated C (`build/mod/GP7E01/…-6479c171fb34a4f9/dolrecomp-output/generated/chunks`, the main module build that kept its C; the active module `…-4abb1472e84549f5` comes from the same generator) or in the REL C under `build/overlays/generated`, or in runtime source.
- **[name inferred]**: the address and the behaviour are checked, the SDK name is my reading.
- **[assumed]**: not checked here.

## 1. How switching works on the recompiled path today

### 1.1 What the generated code does with control flow [checked]

- `bl` to another chunk sets `ctx->lr` and `ctx->pc` and returns to the dispatcher. `bl` inside a chunk is a `goto`. `blr`/`bctr` set `pc` and jump through a per-chunk `switch`, or return to the dispatcher if the target isn't in the chunk. **No guest frame ever lives on the host stack**: `DOLRECOMP_C_MAX_CALL_DEPTH` and `dolrecomp_call_enter` exist in `generated.h` but no chunk in the main module or the overlay library calls them.
- Every instruction has a label, and return addresses are in the `switch`, so any saved LR or SRR0 is a valid entry.
- Loop back-edges check `ctx->downcount <= -256` (`DOLRECOMP_C_LOOP_CYCLE_BUDGET`) and return to the dispatcher when the budget is used. The core resets `downcount` after each dispatch, so a spinning loop comes back to the dispatcher about every 256 charged cycles.
- `mtmsr` is just `ctx->msr = r`. `mfmsr` reads it. Neither ends the chunk.
- `rfi` calls `ppc_rfi` (MSR from SRR1, `pc = SRR0`) and returns. `sc` calls `ppc_system_call_exception` (vector 0xC00) and returns. `mftb`/`mftbu` read `cpu->timebase` (`ppc_mftb`, `GXRuntime/src/core/cpu.c`).
- `mtdec` (`0x8009D810`, the only one outside the debugger) is emitted as `ppc_fallback_instruction`, so it goes to the interpreter, or to the SPR hook with `STATICRECOMP_NATIVE_SPR=1`. The hook raises the decrementer exception when bit 31 goes 0→1 and calls Dolphin's `DecrementerSet` (`StaticRecompCore_Hooks.cpp`).
- Every FPU instruction checks MSR.FP first (`ppc_fp_available_inline`). This is how the OS's lazy FPU switching works (see 1.3).

### 1.2 Where exceptions enter [checked: `StaticRecompCore_Run.cpp`, Dolphin `CoreTiming.cpp`]

- External interrupts and the decrementer are taken only **between dispatches**, never inside a chunk. In practice: when the Dolphin slice ends (`CoreTiming::Advance` → `CheckExternalExceptions`), or right after a dispatch whose PC follows an `mtmsr` (`after_mtmsr`). They need MSR.EE = 1.
- Dolphin then does the hardware entry (SRR0/SRR1, MSR with IR/DR off, PC = `0x500` or `0x900`). The OS's vector code, copied to low memory from the template at `0x8009E244`, saves r3-r5, CR, LR, CTR, XER, SRR0/SRR1 into the context at physical `0xC0`, switches translation back on and does an `rfi` to the handler in the table at `0x80003000 + 4 × exception`. This real-mode code runs from the overlay library's `REAL_MODE_CODE`.
- Handlers in that table **[checked]**: external interrupt `0x800A2174` (saves the rest, branches to `__OSDispatchInterrupt` `0x800A1E30`); decrementer `0x8009EAB4` (branches to the alarm callback `0x8009E884`); FPU unavailable, installed by the code at `0x800A0724` (handler `0x800A0698`, the FPU context switch with `rfi` at `0x800A0718`). `__OSSetExceptionHandler` is `0x8009E214`, `__OSGetExceptionHandler` `0x8009E230` **[name inferred]**.
- `__OSDispatchInterrupt` reads PI cause and mask at `0xCC003000`/`0xCC003004`, calls the handler of the highest-priority cause with the scheduler disabled (`0x800A4E18` / `0x800A4E58`), then calls `__OSReschedule` (`0x800A5324`) and leaves through `OSLoadContext`. It also stamps the time of the last interrupt (`OSGetTime` at `0x800A2114`).

### 1.3 OS threads [checked; names inferred]

| Function | Address | What it does |
|---|---|---|
| `OSDisableInterrupts` / `OSEnableInterrupts` / `OSRestoreInterrupts` | `0x800A1958` / `0x800A196C` / `0x800A1980` | `mfmsr`, change EE, `mtmsr`, return the old EE |
| `OSSetCurrentContext` | `0x800A0148` | writes `0x800000D4` and physical `0x800000C0`; sets MSR.FP only if this context owns the FPU (`0x800000D8`) |
| `OSGetCurrentContext` | `0x800A01A4` | reads `0x800000D4` |
| `OSSaveContext` | `0x800A01B0` | **setjmp-like**: stores r13-r31, GQRs, CR, LR (also as SRR0), MSR, CTR, XER, r1, r2, sets the saved r3 to 1, returns 0 |
| `OSLoadContext` | `0x800A0230` | restores everything, EE off, `rfi` to SRR0 with SRR1. If SRR0 is inside `OSDisableInterrupts` (`0x800A1958` < SRR0 < `0x800A1964`) it rewinds SRR0 to `0x800A1958` |
| `OSClearContext` | `0x800A0310` | clears mode and state, drops FPU ownership |
| `SelectThread` (static) | `0x800A50FC` | picks the highest ready priority from the run queues, calls the switch callback, `OSSetCurrentContext` + `OSLoadContext` |
| `__OSReschedule` / `OSYieldThread` | `0x800A5324` / `0x800A5354` | |
| `OSCreateThread`, `OSCancelThread`, `OSResumeThread`, `OSSuspendThread` | `0x800A5390`, `0x800A565C`, `0x800A5818`, `0x800A5AA0` | the four the 32 minigame RELs call (32 sites each) |
| `OSSleepThread` / `OSWakeupThread` | `0x800A5C10` / `0x800A5CFC` | |
| `OSSetThreadPriority` / `OSGetThreadPriority` | `0x800A5E00` / `0x800A5EC0` | the mic raises its priority each frame |
| `OSSetIdleFunction` | `0x800A5EC8` | creates **one** idle thread (object at `0x802B8978`) at priority 31; returns 0 if it is busy |
| Semaphores: init, wait, signal | `0x800A4750`, `0x800A47A8`, `0x800A4818` | the REL coroutine wrapper's wait and signal |

State: run queues at `0x802B8878` (32 × 8 bytes), idle context at `0x802B8FA8`. Run-queue bits at `r13-28360`, reschedule hint `r13-28356`, scheduler-disable count `r13-28352`, switch callback `r13-31552`. Current thread `0x800000E4`. OSThread fields used: state `+712`, priority `+720`, queue `+732`, links `+736/+740`. OSContext: CR `+128`, LR `+132`, CTR `+136`, XER `+140`, SRR0 `+408`, SRR1 `+412`, state `+418`, GQR1-7 `+424`.

**A switch today:** `SelectThread` calls `OSSaveContext` on the current context. It returns 0, the new thread's context is loaded and `rfi` sets PC. Later another switch loads the old context: `rfi` lands on the return address of the `bl OSSaveContext` (`0x800A5200`) with r3 = 1, and `SelectThread` returns. This is only guest registers plus guest memory, so it works on the dispatcher with no host support.

**Idle loop** `0x800A5248`-`0x800A5250` (inside `SelectThread`): with EE on, it spins on the run-queue bits. The prepare tool finds it by pattern (`DetectSdkIdlePc`, `tools/mp7_prepare.cpp`) and writes `StaticRecompIdlePC = 0x800A5248`. When a dispatch ends there, `CoreTiming::Idle()` skips to the next event. The loading thread (`LoadProcExec`) and the movie decoder (`THPDecodeFunc`) are **real priority-31 threads**, not the idle loop. The loop is reached only when they are blocked too, so skipping it skips no work.

**Lazy FPU:** a thread that doesn't own the FPU runs with MSR.FP = 0. Its first FPU instruction raises exception 7, and the handler at `0x800A0698` saves the previous owner's FPRs and loads the new one's. A host may keep this (the check is one bit test) or turn it off with `ppc_lazy_fp_set_enabled(false)`. That is safe only if nothing else depends on FP ownership **[assumed]**.

### 1.4 HuPrc processes, `gcsetjmp` and `gclongjmp` [checked]

- `gcsetjmp` `0x8000B72C`: stores LR, CR, r1, r2, r13-r31, f14-f31 and FPSCR into the buffer, returns 0. `gclongjmp` `0x8000B7A0`: restores them, puts the value in r3 (1 if it was 0), `mtfsf`, `blr` to the saved LR.
- Generated code: plain loads and stores, then `blr` → `ctx->pc = lr` → chunk `switch` or dispatcher. The resume address is always the instruction after a `bl gcsetjmp`, which has its own label. **The classic setjmp hazard of a static recomp doesn't exist here**, because no host frame is skipped or reused. It would come back if calls were ever made native (A3/B1 already say so).
- Scheduler, process buffer `processjmpbuf` at `0x80281978`. `HuPrcCall` `0x8000E8F4` is called **once per frame with tick 1** from the main loop (`0x80005AB0`). It runs `gcsetjmp(&processjmpbuf)`, then for each process `gclongjmp(&proc->jump, 1)`. A process gives control back by `gcsetjmp(&proc->jump)` then `gclongjmp(&processjmpbuf, 1)`: in `HuPrcSleep` `0x8000E7E4`, `HuPrcVSleep` `0x8000E864`, and the child wait `0x8000E2B4` **[name inferred]**. The process end `0x8000E6E4` jumps with 2.
- A new process (`HuPrcCreate` `0x8000DD90`, child version `0x8000E038` **[names inferred]**): `gcsetjmp(&proc->jump)`, then the saved LR is set to the process function and the saved SP to its new stack. The first `gclongjmp` enters the function at its start. Killing a process sets the saved LR to `0x8000E6E4` (at `0x8000EA44`).
- Process fields: exec state `+28`, sleep counter `+36` (frames, reduced by the tick), jump buffer `+48`, heap `+24`. A stack canary byte `0xA5` at heap+4 is checked on every return. A bad canary reports and hangs in `b .` at `0x8000E96C`. Current process `r13-29864`, list head `r13-29860`.
- **Process sleeps count frames, not time.** Process timing therefore follows the number of `HuPrcCall` calls, which is one per main-loop pass. A host that runs the main loop at 59.94 Hz keeps it right.

## 2. Interrupt sources with native disc, pad, card and mic

Handlers are from `hardware-access.md` §7 and were re-read here where marked. "Needed" means needed with `--native-io all`.

| Source (OS #) | Guest handler | Needed? | Rate | What depends on it |
|---|---|---|---|---|
| VI retrace (24) | `0x800ACB9C` **[checked]** | **Yes** | 59.94 Hz, once per field | Pre-retrace callback (`r13-28108`, `HuDvdErrDispIntFunc`), `retraceCount++` (`r13-28124`), post-retrace callback (`r13-28104`, `PadReadVSync`: pads, `msmSysRegularProc`, `HuMCPeriodicProc`), then `OSWakeupThread` on the retrace queue (`r13-28116`). Also reads the VI position and field registers (`0x800AED24`, `0x800AE8C8`) and calls `0x800C89E0` (SI side, name not checked) |
| PE finish (19) | `0x800B8678` **[checked]** | **Yes** | After every `GXSetDrawDone`: 3 in `HuSysDoneRender` (`0x8000B3A4`), 1 in `Hu3DExec`, more in some minigames | Sets the draw-done flag `r13-27624`, wakes `GXWaitDrawDone` (`0x800B8354`) / `GXDrawDone` (`0x800B83A0`), which sleep in a loop on it. A missing finish **hangs the main thread** |
| PE token (18) | `0x800B85AC` | Harmless | 2 per frame, only with `HuPerf` | Stopwatch only (tokens `0xFF00`/`0xFF01`) |
| CP FIFO (17) | `0x800B6364` | No | Never with a native GX FIFO | Watermark overflow and underflow |
| AI DMA (5) | `0x800B2328` | Yes while MusyX runs as guest code | One per DMA block, about every 5 ms **[assumed]** | MusyX `fn_800F1408` → `msmSysServer`; `THPAudioMixCallback` during movies |
| DSP (7) | `__DSPHandler` `0x800B4754` | Yes while MusyX runs as guest code | One per AX frame after each AI block **[assumed]** | MusyX task done. `salInitDsp` sleeps on it at boot (`OSSleepThread` call at `0x800F1794`). Card unlock's DSP task is gone with the card HLE |
| ARAM DMA (6) | `0x800B293C` → `__ARQInterruptServiceRoutine` | **Yes** | After every `ARStartDMA`; may complete at once | ARQ callbacks for `HuAR_*` data loads and MusyX samples |
| DI (21) | `__DVDInterruptHandler` `0x800A8658` | **Yes** | One per DVD command, at the drive-like delay | With `--native-io disc` the handler stays guest code (`mp7_hle_disc.cpp`). The delays are required (see HANDOFF) |
| SI (20) | `SIInterruptHandler` `0x800C729C` | No with the pad HLE (it is in `hle_functions.txt`) | | |
| EXI (9-16) | `EXIIntrruptHandler`, `TCIntrruptHandler`, `EXTIntrruptHandler` | No with the card and mic HLE | | Slot B is the mic |
| Reset switch (22) | `0x800A37C8` | No | | B + X + Start is software; the restart HLE handles it |
| Memory (0-4) | `MEMIntrruptHandler` | No | | |
| Decrementer (exception 8) | `0x8009EAB4` → `0x8009E884` | **Yes** | When the earliest alarm is due | See below |

**Alarms [checked: callers of `OSSetAlarm` `0x8009E684` and `OSSetPeriodicAlarm` `0x8009E6EC`]:** the game sets one, the 5 ms mic wake-up in `HuMCPeriodicProc` (`0x8009C8DC`). The SDK sets DVD timeouts (`0x800A8AE4`-`0x800AAFB0`, inside the replaced `DVDLow*`), card timeouts (`0x800BED08`-`0x800BF11C`), the delayed SI transfer (`0x800C8020`), and the mic's only periodic alarm. No REL calls `OSSetAlarm`. With all native parts on, the alarms left in use are **the mic ones, only in mic games**, plus anything the HLE leaves to guest code. The alarm code programs DEC through `0x8009D810`: 0 if already late, the delta if under 2³¹, otherwise `0x7FFFFFFF`. The alarm queue head is `r13-28496`.

**Safe points.** Deliver only at a dispatch boundary, with EE = 1, in this order: (1) synchronous ones the code raised itself (FP unavailable, `sc`), (2) the decrementer and external interrupts. Today's boundaries already give a latency of at most about 256 cycles inside a spinning loop, so keep them:

- a return to the dispatcher (cross-chunk `bl`, `blr`/`bctr` out of the chunk, `rfi`, `sc`);
- a back-edge that used up its budget;
- the idle PC;
- after a host HLE call.

Never stop in the middle of a chunk. Then the `OSDisableInterrupts` rewind in `OSLoadContext` never matters.

**How to enter a handler on a native host.** Either keep the hardware model (SRR0/SRR1, MSR, PC = vector, and run the vector code with translation off), or do the vector's work on the host: store r3-r5, CR, LR, CTR, XER, SRR0/SRR1 into the current context (`0x800000D4`), set r4 to it and jump to the handler from `0x80003000 + 4 × n` with IR/DR on. The second way avoids real-mode code entirely **[assumed safe; the vector template is `0x8009E244`-`0x8009E2D8`]**. Either way, `__OSDispatchInterrupt` and each handler read and acknowledge device registers (PI cause/mask; VI `0xCC002030`; PE; AI/DSP `0xCC00500A`; DI). The host must model those registers minimally, or replace the handlers at function level and run their callbacks, wake-ups and `__OSReschedule` itself.

## 3. Timing risks for a native host

All guest time comes from `mftb` in four functions **[checked]**: `OSGetTime` `0x800A67F0` (TBU/TBL/TBU retry), `OSGetTick` `0x800A6808`, `__OSGetSystemTime` `0x800A6810` (adds the bias at `0x800030D8`), `__OSTimeToSystemTime` `0x800A6874`. Code converts ticks with the bus clock at `0x800000F8` (`(bus / 4) / 1000` per ms, 109 such loads). Today the time base moves by charged guest cycles / 12 during a burst and is resynced from Dolphin at each burst start (`StaticRecompCore_Sync.cpp`).

| What | Where | Effect if time is wrong |
|---|---|---|
| **RNG seed** | `frand` `0x80041C68` (and `0x80041BD8`): if the seed `r13-29280` is 0 it becomes `OSGetTime() ^ 0xD826BC89`. The main loop calls `frand` every frame (`0x80005AFC`) | Board and computer-player randomness depends on the time base at the first call. Netplay and replays need it equal on every machine |
| **REL RNG seeds** | `OSGetTick()` passed straight into a REL function in `m701`, `m720`, `m745` and others (62 `OSGetTick` sites in 42 RELs, 21 `OSGetTime` sites in 12) | Same: minigame randomness |
| **Board time budget** | `0x801E3A88` (board code, name not checked): repeats work while `OSGetTick() - start <= limit` (`0x801E3F8C`-`0x801E3FA4`), with its own loop bound | How much is done per frame depends on how fast guest time moves per instruction. With wall-clock time it differs between PCs (desync). With frozen time it runs to its own bound |
| **Busy-waits without sleeping**, 500 ms limit | Sound wait `0x80043578` and `0x800437D0` (polls MusyX); mic `0x80098C24`, `0x8009B258`, `0x8009C150` (polls `MIC*` until not busy); disc-error thread `0x80072790` (500 ms) | Time must advance **while the guest spins**, and interrupts must arrive in the loop. Otherwise the loop hangs or ends at once |
| Wall-clock waits with frame sleeps | Sound process `0x80042C04` (800 ms, then 1000 ms limit, `HuPrcVSleep` each pass); `bootDll` logo (at least 1500 ms) | Timing of the logos and the sound-load fallback |
| VI retrace count spins | Main loop `0x80005A5C`-`0x80005A78` spins on `VIGetRetraceCount` while the disc-error flag is set; `HuSysDoneRender` waits for a minimum of retraces (`r13-29924`) with `VIWaitForRetrace` `0x800AD5E8` | 60/30 FPS pacing comes only from VI interrupts |
| VI beam position | `VIGetCurrentLine` `0x800AE9CC`, called only by SI (`0x800C746C`); half-line read `0x800AE88C` (from `0x800AE954`); VI handler position reads | Only SDK code. Return a consistent value, or HLE |
| SDK delay loops | `__OSInitAudioSystem` (`0x8009F6C8`), AI rate sync `0x800B242C` (spins on the AI sample counter vs `OSGetTime`), GX reset and abort (`0x800B5154`, `0x800B80F4`), reset paths (`0x800A48C0`-`0x800A49DC`), `__EXIProbe` debounce (`0x800C5834`) | Gone when those subsystems are replaced. Otherwise time must advance in the loop |
| Timestamps | Card file times (`0x800C3058`, `0x800C3D50`, `0x800C4E30`), THP (`0x8006F1B4`, `0x80070B84`), debug print `0x8005A990` | Harmless, but save bytes then differ by time |

### What the host's time base must provide

1. **Rate:** 40.5 MHz (bus 162 MHz / 4). Set `0x800000F8` = 162,000,000 and `0x800000FC` = 486,000,000 before `main`. Keep the bias at `0x800030D8` as the guest writes it.
2. **It moves with guest execution**, not only per frame. Advance it by charged guest cycles (the existing `downcount` charges / 12, plus the fixed charge per HLE call), so busy-waits end and the board budget loop does a fixed amount of work. A clock derived only from the frame counter (as B1 proposes for netplay) **breaks the spinning 500 ms loops**, unless the host also delivers retraces from guest cycles while the guest spins.
3. **One clock for all events.** Schedule VI, DEC, DI completion, AI/DSP and ARAM completion on that same guest-cycle clock. Skipping the idle loop jumps the clock to the next event. Pace the host to wall time **only at VI retrace** (sleep until the real 1/59.94 s has passed). Normal play then matches real time at frame level and stays deterministic below it.
4. **Deterministic mode** (netplay, tests, replays): the same as 3 with no wall-clock input at all. Cycle charges, HLE charges, device delays and event order must be pure functions of guest state. Optionally pin the `frand` seed (`r13-29280`) at boot for tests. Never resync the time base from the host clock in this mode, as `SyncIn` does today.
5. **DEC counts down at the same 40.5 MHz.** A write that sets bit 31, or crossing 0 → -1, raises the exception at the next safe point. `mtdec` must become native (`STATICRECOMP_NATIVE_SPR=1` path) so it doesn't need the interpreter.
6. **Monotonic** time, with TBU/TBL read as one 64-bit value (the `OSGetTime` retry loop then always ends on the first pass).

## 4. Biggest risks

1. **Wall-clock time in normal play desyncs netplay and changes AI results.** The RNG seeds (`frand`, REL `OSGetTick` seeds) and the board budget loop at `0x801E3A88` read the time base. Use the guest-cycle clock everywhere and pace only at retrace.
2. **A missing PE finish or VI interrupt hangs the main thread**, because `GXDrawDone` and `VIWaitForRetrace` sleep in loops. The idle threads would then run forever with no error. Add a dev-build watchdog: no retrace wake-up for N host seconds → report.
3. **Handlers touch hardware registers.** `__OSDispatchInterrupt`, the VI handler and the PE, AI, DSP, ARAM and DI handlers read cause and status registers. A native host needs a small PI/VI/PE/DSP/AI/DI register model, or function-level replacements that keep the callback order: pre-retrace, count, post-retrace, wake-up, reschedule.
4. **Spinning waits need time and interrupts inside the loop.** Keep the 256-cycle back-edge exit and poll for pending events there.
5. **Making calls native later** would break `gcsetjmp`/`gclongjmp`, `OSSaveContext`/`OSLoadContext` and the mid-function resume points. Keep the dispatcher model in Phase 3.
6. **Only one idle-function thread.** Loading and THP can't both use it. The game already lives with that, but a host that "helps" by running idle work itself would change the order.
