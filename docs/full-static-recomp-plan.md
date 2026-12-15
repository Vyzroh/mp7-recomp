# Plan: Full Static Recompilation of Mario Party 7 (GP7E01)

**Status (2026-12-15, 06:35 UTC):** Phases 0, 1 and 2 done; they still need the owner's play-testing against the hybrid build. With every native part on (`--native-io all`), all 120 boards, minigames and menus run natively on the runner, with no interpreter, JIT or fallback. Phase 3 in progress: the new host `MP7NativeHost` (`tools/gp7runtime`, no Dolphin core) boots through the title and file select to the main menu, with native sound (`gp7audio`), memory card and Vulkan/D3D drawing (`gp7video`); its main-menu picture matches the runner's. A 120-entry pass on the new host was running at the end (`work/native-test/host-all`). Next: the GPU on its own thread, then window, live input and pacing (code written, not built). See `HANDOFF.md`, "How to continue".

**Owner decision, 2026-12-15:** only USA Rev 1 (`GP7E01`, revision 1) is supported for now; setup rejects Rev 0 with a wrong-input message. Rev 0 support is possible future work (it needs its own addresses, hook list and overlay tables).

**Owner decision, 2026-12-15:** the finished product has **no hybrid build and no JIT fallback**. A native compile that fails during setup is a setup error with its own exit code and the cause in `{data}/Logs`, not a quiet switch to the JIT. Until Phase 2 is done the fallback stays as a development aid only; removing it is part of Phase 3. Because setup must then always compile everything, compile time is a workstream of its own (see "Compile time").
**Date:** 2026-12-14
**Markers:** **[Checked]** = confirmed against the files or source named beside it. **[Corrected]** = the first draft was wrong. **[Open]** = not confirmed yet.
**Target:** Mario Party 7, USA Rev 1 (`GP7E01`, `main.dol` SHA-256 `57946fbb…2361a74`)

## 1. Goal and definition of done

Today the port is a hybrid:

- DolRecomp lifts `main.dol` (~586k instructions) to C, and Zig/Clang compiles it into `gGP7E01_recomp`.
- ModernGekko (RecompCore, a Dolphin fork) loads that module and still emulates everything around it: Flipper/GX, the DSP, memory and MMIO, CoreTiming, EXI/SI/DI, and the OS through real hardware behaviour.
- All 129 `.rel` modules (boards, menus, minigames) and any code edited by a Gecko patch run on Dolphin's JIT. This is why the 16:9 code made the game slower: it edits recompiled matrix code, so those functions drop to the JIT.

**"Fully off emulation" means, concretely:**

1. **No CPU emulation.** Every instruction the game executes, in `main.dol` and in every REL, runs as natively compiled code. There is no JIT and no interpreter in a release build. An unknown branch target is a logged fatal error, not a fallback.
2. **No hardware emulation.** No CoreTiming cycle scheduler, no MMIO register models, no emulated DMA engines. The Dolphin SDK libraries the game calls (OS, DVD, CARD, PAD, SI, EXI, VI, AI, AR/ARQ, AX, GX) are replaced by native implementations at the function level, the way N64ModernRuntime replaces libultra and UnleashedRecomp replaces the Xbox 360 kernel.
3. **High-level graphics and audio.** GX command streams go to a native renderer on Vulkan/D3D12/Metal, and audio is mixed natively. Interpreting GX commands is how every recomp renderer works (RT64 interprets N64 display lists the same way), so this counts as a native renderer, not emulation. There is no cycle-timed GPU and no emulated FIFO timing.
4. **Same player experience.** RecompLauncher setup and settings, saves, netplay, the mic, achievements and mods keep working, and existing memory-card saves carry over.

What stays the same: the game's data lives in a guest memory image (24 MB MEM1 plus 16 MB ARAM as plain buffers) that recompiled code reads and writes with byte swapping. Every PowerPC recomp works this way (XenonRecomp, ReXGlue), and it keeps achievements, netplay hashing and mods simple.

## 1a. Findings from the local disc (checked 2026-12-14)

Checked against the extracted ISO in `work/game/`:

- `sys/boot.bin`: `GP7E01`, revision 1, "Mario Party 7". This matches the Rev 1 target.
- **[Checked: `boot.bin` bytes 6-7, SHA-256 of `main.dol`, a parse of every REL header and relocation table]** The disc revision, the DOL hash, the 129 files, module IDs, imports and code size in this section all hold.
- `files/dll/` holds **129 `.rel` files** (REL format version 3, 16.9 MB in total), each with a matching `.str` file. The `.str` files hold only the original build path of the module's ELF (for example `e:\mp7_usa\prog\DLLS\bootDll\bootDll.elf`), not symbols.
- **The RELs hold about 11.7 MB of executable code, roughly 2.9 million instructions. That is about 5 times the ~586k instructions in `main.dol`.** Most of the game's code lives in the overlays. Today all of it runs on the JIT, and it is the main reason full coverage matters. The largest RELs are minigames: `m739DLL` 233 KB, `m745DLL` 215 KB, `m725DLL` 207 KB, `m709DLL` 203 KB, `mdsing7dll` 201 KB.
- **Every REL has module ID 1, and none imports from another REL.** They import only from `main.dol` (module 0) and from themselves. The loader code confirms one overlay at a time (see 1b), and REL code never calls into another REL directly. This simplifies A2 a lot: the runtime identifies the loaded REL by its file (name plus hash) at link time instead of by module ID, and only one REL function table is active at once.
- Audio data is `sound/MP7_SND.msm` plus the `MP7_Str.pdt` stream file. This is Hudson's `msm` sound library on top of MusyX. The DSP ucode is now identified as an AX ucode (see 1b and B3).
- The `mic/` folder holds the mic minigame data (`bnf`, `ctx`, `lng`), so the mic path in B3 needs to match the game's voice-recognition library as well.

## 1b. Technical review (2026-12-14)

Read-only checks against this checkout, the extracted disc and the public decomp. Addresses are for this disc's `main.dol`. Function names come from the decomp's `symbols.txt`.

### RELs in DolRecomp and ModernGekko

- **[Corrected] DolRecomp already takes REL input**, as a single file or a folder (`src/frontend/container/rel.c`, `emit_rel_directory` in `src/app/pipeline.c`, README "REL Modules"). It parses sections, applies all the relocation types this game uses, and emits C.
- **[Checked: ran the built `dolrecomp.exe` on each REL, output to a temp folder]** All 129 RELs convert one at a time without an error: 2,925,500 instructions decoded, 3,000 of them "unknown" (24 in each of 125 RELs). **[Checked]** Those are AltiVec instructions in two compiler helpers that nothing refers to, so they are harmless. **[Open]** Whether the generated C compiles and runs correctly.
- **[Checked: ran it on `files/dll/`]** Folder mode fails at once with `duplicate REL module id 1`, because every MP7 REL has ID 1.
- DolRecomp links each REL at a **fixed virtual base** (default `0x80500000`) and bakes those addresses into the C. It isn't position-independent.
- **[Checked: source]** The runtime side partly exists too. Module ABI v3 has `rel_modules`, and `StaticRecompCore_SMC.cpp` (`RefreshRelSections`, `ResolveNativeAddress`, `TranslateRelAddress`) scans guest RAM for the REL header and maps run-time addresses to linked ones. It can't be used for MP7 as it is:
  - Nothing fills the table. `gen_module_tables.py` and `module_export.c` handle only the DOL, and so does the port in `tools/mp7_prepare.cpp`.
  - It matches on module ID, section count, table offset, version and section sizes. MP7 has only 5 distinct header combinations. The full section sizes are unique across the 129 files, so matching could work, but it identifies a REL by size, not by content.
  - Address translation happens only in the slow external read/write hooks. A baked address such as `0x8050xxxx` is inside MEM1, so `get_ram_ptr` in `GXRuntime/include/core/cpu.h` accesses it directly and reads the wrong memory. Linking outside RAM doesn't fix this, because the chunk lookup table only covers RAM addresses. Baked addresses that are stored to memory or compared would also be wrong.
  - A miss rescans all of MEM1 for every listed module, which is too slow for 129 of them.
- **Conclusion:** A2 extends existing code instead of starting from nothing, but relocation-aware output and a new load hook are still required.

### Overlay loader

- **[Checked: disassembly of `main.dol`, matched to decomp names]** The path is `omOvlCallEx`/`omOvlGotoEx`/`omOvlReturnEx` → `omWatchOverlayProc` (`0x8003C3A4`) → `omDLLStart` (`0x80041430`) → `omDLLLink` (`0x80041774`) → `OSLink` (`0x800A2768`). Closing goes through `omOvlKill` (`0x8003C6F4`) → `omDLLNumEnd` → `omDLLUnlink` (`0x800418AC`) → `_epilog`, `OSUnlink`, then three heap frees.
- **Only one overlay is resident at a time.** `omWatchOverlayProc` starts the next one only when no overlay is current, and it is the only caller of `omDLLStart`. The loader itself could hold 20 (`omDLLinfoTbl`, `0x80293380`) and has a path that runs `_epilog` but keeps the REL linked. That path needs an end flag other than 1. All 149 calls from RELs and the direct calls in `main.dol` pass 1, and no REL calls the loader functions directly. **[Open]** Confirmed at run time only from boot to the main menu, so assert this in dev builds.
- The game uses `OSLink`, never the fixed variant: the only call to the shared link routine passes 0.
- **BSS is a separate heap allocation**, not placed after the module. Each section needs its own base.
- The REL's load address comes from the heap, so it isn't guaranteed. The widescreen Gecko code patches addresses such as `0x804DFA10`, above the end of the DOL's BSS (`0x802F7F90`), behind compare-and-run checks. These must be overlay code, so the code relies on overlays landing at stable addresses.

### DSP and audio

- **[Checked: hashed the ucode in `main.dol` with Dolphin's `HashEctor`]** The game uploads an **AX ucode, CRC `0x3AD3B7AC`**, from `0x8026D3A0`, length `0x1EC0`. Dolphin's `UCodes.cpp` sends this CRC to `AXUCode` (it lists Paper Mario: TTYD there). `salInitDsp` (`0x800F1694`) loads that address and length into the DSP task, so this is the ucode in use.
- **The CPU side is MusyX, not Nintendo's AX library.** `salInitDsp` and the `snd*` functions are MusyX, `msm/*.c` sits on top, and there is no AX SDK version string or `AXInit` symbol.
- Streamed music goes through `msmstream.c` and MusyX's `sndStream*`. **[Checked: static]** Disc streaming is dead code: `HuAudStreamPauseOn/Off` are called only from jump stubs in `game/kerent.c` that nothing refers to.

### Processes and threads

- **[Corrected] `setjmp`/`longjmp` isn't rare here: it is the game's main scheduler.** Hudson's `HuPrc*` process system switches guest stacks with `gcsetjmp` (`0x8000B72C`) and `gclongjmp` (`0x8000B7A0`) on every `HuPrcSleep`, `HuPrcVSleep` and `HuPrcCall`. The affected design choices are in A3 and B1.
- **[Checked: generated C]** Today's C output keeps no game call stack on the host. `bl` and `blr` set `ctx->pc` and return to the dispatcher (or jump within the chunk), so process and thread switches already work.

### Decomp symbols

- **[Checked: hashes]** `mariopartyrd/marioparty7`'s `config/GP7E01/config.yml` lists the same SHA-1 as the local `main.dol`, and all 129 REL hashes match too. **Its symbols apply to this disc with no porting.** Its README says "Rev 0", but `boot.bin` here says revision 1, so treat that label as wrong or unclear.
- `symbols.txt` has 8,952 functions, of which 3,754 still have placeholder `fn_` names. Boundaries are reliable apart from `BranchComChoiceGet` (`0x8021DBB4`), which is 8 bytes too short. Names help only in part, and all 36,141 game functions in the RELs have placeholder names. The repository is CC0-1.0.

### Other corrections

- **[Checked: every `lis` in `main.dol` and the RELs]** No code loads the direct EFB access address (`0xC800xxxx`), and the decomp has no `GXPeek*` symbol, so the claim that some minigames use `GXPeekZ` is unsupported. `EFBAccessEnable = False` in `GP7E01.ini` agrees.
- RELs load only one hardware address, `0xCC01` (2,010 times), which addresses the GX write-gather pipe. Game code therefore writes vertices straight to the pipe, so the renderer must accept raw pipe writes and not just `GX*` calls.
- **[Checked: source]** The `fallback=` number printed at shutdown counts only interpreter steps. Calls to the fallback JIT are not counted, so `fallback=0` does **not** prove that no JIT ran. The same check in the recomp skill has this gap.
- **GXRuntime is already vendored** in `lib/ModernGekko/vendor/dolphin/GXRuntime`: a runtime without Dolphin or a JIT, with devices, some HLE (DVD, CARD, input), an Aurora fork and a Dolphin-derived GX renderer (`gxcore`). Its README reports about 11 FPS in matches and testing on macOS only. The first draft missed it.

## 2. Target architecture

```
                ┌──────────────────────────────────────────────┐
                │ MP7RecompRunner (native host executable)     │
                │  SDL3 window/input/audio · config.ini · UI   │
                └──────────────┬───────────────────────────────┘
                               │
  ┌────────────────────────────┼─────────────────────────────────────┐
  │ GP7Runtime (new, replaces ModernGekko/Dolphin core)              │
  │                                                                  │
  │  Guest memory (MEM1, ARAM, locked cache)   Function table         │
  │  OS layer: guest contexts, alarms,         (guest addr → native)  │
  │    interrupts at safe points, timebase     REL linker hooks       │
  │  DVD → extracted files/   CARD → GCI dir   PAD/SI → SDL3          │
  │  EXI mic → SDL3 capture   VI → frame pacer AX/DSP → native mixer  │
  │  GX → command decoder → Renderer (Vulkan/D3D12/Metal/GL)          │
  │  Netplay (lockstep)  Achievements (rl_ach)  Mod/hook ABI          │
  └──────────────────────────────────────────────────────────────────┘
                               │
  ┌────────────────────────────┴─────────────────────────────────────┐
  │ gGP7E01_recomp.{dll,so,dylib}, built on the player's PC          │
  │  main.dol functions + all 129 RELs + compiled patches            │
  └──────────────────────────────────────────────────────────────────┘
```

## 3. Workstream A: Full code coverage

### A1. Function discovery and symbols

- Use **decomp-toolkit (`dtk`)** analysis to find function boundaries, jump tables and REL sections. It already handles GameCube DOL+REL layouts and SDK signature matching.
- Use the **mariopartyrd/marioparty7** decomp's `config/GP7E01/` (splits, `symbols.txt`) and `config/dll/rels/*/symbols.txt`. **[Checked]** Its hashes match this disc exactly, so no signature matching is needed (see 1b). DolRecomp's `--map` option reads a linker MAP, so `symbols.txt` needs a small converter. Its sister projects (MP4 to MP6) share most of the Hudson engine and the SDK.
- We commit only symbol/address metadata (addresses, names, sizes), never code or assets. That respects the zero-game-files rule. The game binary is still read only on the player's PC during `prepare`.
- Hand-written SDK assembly (`OSLoadContext`, `OSSaveContext`, `__OSPSInit`, exception vectors, `PPCHalt`, `__OSDispatchInterrupt`) is not recompiled. Those functions get native HLE replacements (Workstream B).

### A2. Recompiling RELs (overlays)

MP7 loads RELs at run time with `OSLink` into heap memory, so their load address isn't fixed. **[Corrected]** DolRecomp already parses, relocates and emits RELs, and ModernGekko has partial REL mapping (see 1b). The work is to extend them, following N64Recomp's approach to relocatable overlays:

1. At `prepare`, run DolRecomp on every `.rel` in `files/dll/`. Either call it once per file, or change folder mode to key modules by file instead of module ID. Each REL needs its own symbol prefix or object, because the chunk names repeat.
2. Recompile each REL's executable sections (about 2.9M instructions across 129 files, see 1a) as **position-independent native code**. This is the main generator change, since DolRecomp bakes in a fixed base today. The relocation table names every instruction that refers to an absolute address or to `main.dol`. Calls inside a REL (84,261 `bl`) have no relocation and must be decoded. For the relocated ones, the generator emits `rel_base[section] + offset` (for self-references) or the resolved `main.dol` address (for imports from module 0), instead of a baked constant. Guest PC and LR values must be real run-time addresses too, because the game stores them.
3. In the runtime, hook `omDLLLink` and `omDLLUnlink` (they know the file name) plus `OSLink`/`OSUnlink`. All RELs share module ID 1, so the loaded REL is identified by file name and hash. Let the game's own linker relocate the REL in guest RAM as it does now. Then record each section's base address, including the separately allocated BSS, and register the REL's functions in the function table at their real guest addresses. `_prolog`/`_epilog` calls go to the native functions. No REL has an `_unresolved` function.
4. Treat `ICInvalidateRange` as a no-op apart from the REL-load bookkeeping above.
5. Key each REL's native code by **file name plus the SHA-1 of the REL file**. The module ID is always 1, so it can't be part of the key. This way a modified REL (a mod) is detected and rebuilt rather than silently mismatched.
6. Replace the chunk hash check for RELs. Relocated code differs from the file, so compare the unrelocated file hash at link time or mask the relocated fields.
7. Assert in dev builds that only one overlay is linked. The loader has 20 slots, so keep the table able to hold more than one.

### A3. Indirect calls, jump tables and function pointers

- **`bctr` jump tables** (switches) **[Corrected]**: DolRecomp has no jump-table detection. `bctr` goes back to the dispatcher, which works because every instruction address is a valid entry. Keep that at first. All 417 `bctr` sites are explained (252 tables, 165 member-pointer thunks), so native `switch` output can be added later from that list.
- **`bctrl`/`blrl` function pointers** (vtables, callbacks, process tables, `OSCreateThread` entry points, alarm handlers): these go through a runtime lookup from guest address to native function pointer. The table is a flat array indexed by `(addr - base) >> 2` for `main.dol`, plus a per-REL table registered at link time. This is like ModernGekko's existing indexed dispatch, without the JIT fallback behind it.
- **Returns (`blr`)** **[Corrected]**: keep today's dispatcher model first, where `bl` and `blr` set `ctx->pc` and the host stack holds no guest frames. Turning them into native calls and returns is a later speed option. It breaks `gclongjmp` unless every `HuPrc` process gets its own host stack (see B1).
- **Mid-function entry** **[Corrected]** is common, not rare. `gclongjmp` resumes the middle of a function on every process switch, and an OS thread switch does the same. Every return address must stay a valid dispatch entry, as it is in DolRecomp's C output now.
- **Miss policy:** in dev builds, log the address, the caller and the REL, and stop. In release builds, show a "please report" dialog with the address and exit with a dedicated exit code. Never fall back silently.

### A4. Coverage tooling

- **Add a JIT counter first.** The existing `fallback=` statistic leaves out JIT runs (see 1b), so it can't be used as the pass test.
- A `--coverage-report` mode in the current hybrid runner logs every JIT block entry (address, REL file name, hit count; the module ID is always 1). Running it through boot, all boards, all minigame categories, Duty Free, 8-player mode, the mic games and the save/load screens gives the real to-do list before the runtime rewrite starts.
- **No recorded regression corpus.** The owner decided on 2026-12-14 to test by playing and comparing with the old hybrid build. An opt-in `--replay` runner option exists if recordings are wanted later.

### A5. CPU accuracy items to carry over

- **304 instructions in `main.dol` still go to the interpreter hook.** Only 11 in `.text` are cache operations, but they ran about 15 million times in 100 seconds. The rest are special-register moves, mostly in SDK and debugger code. Phase 1 must emit native code or calls for the ones that run. The RELs have none.

- Paired-single math, `fres`/`frsqrte` estimate tables, `fmadd` rounding (keep `-ffp-contract=off -fno-fast-math`), FPSCR rounding modes, `dcbz`/locked cache (L2 scratch area at `0xE0000000`), `mftb`, and the quantized loads/stores (`psq_l`/`psq_st` with GQRs). DolRecomp already handles most of these. The goal is to prove it on REL code too.

## 4. Workstream B: Replacing Dolphin with a native runtime

The replacement happens **at the SDK function level**, by address, using the symbol data from A1. Two hook points exist already: `host_call` in ModernGekko, and DolRecomp's `DOLRECOMP_ENABLE_REPLACEMENTS` dispatcher. **[Checked]** A chunk that contains a hooked address can fall back to the JIT (`ChunkContainsHostCall`), so confirm that hooks stay native before relying on them. The strangler strategy in Section 7 uses that to swap subsystems one at a time before Dolphin is removed.

### B1. OS, threads and the scheduler

- **[Corrected] Start without fibers.** With the dispatcher model in A3, a thread or a `HuPrc` process is only guest state: registers in `CPUState` and a stack in guest RAM. One host thread runs the dispatcher and a switch swaps the registers. That keeps uniprocessor semantics and determinism, makes `gcsetjmp`/`gclongjmp` work unchanged, and keeps savestates possible.
- Fibers are needed only if calls later become native host calls. Then each `OSThread` **and each `HuPrc` process** needs one. **[Checked: N64ModernRuntime `threads.cpp`]** "ultramodern" isn't a fiber example: it uses one `std::thread` per game thread.
- Context switches happen inside the HLE'd `OSSleepThread`, `OSWakeupThread`, `OSResumeThread`, `OSSuspendThread`, `OSYieldThread`, mutex/cond/message functions, and when an "interrupt" makes a higher-priority thread ready.
- **Interrupts and alarms** (VI retrace, DVD done, AI DMA, alarm expiry): host-side events are queued and delivered at **safe points**: blocking SDK calls, the idle loop (`0x800A5248`, already known) and loop back-edges in generated code, through a cheap poll-flag check. Callbacks (`OSAlarm` handlers, `VISetPreRetraceCallback`, DVD callbacks) run in the interrupted guest context, as interrupt handlers do on hardware.
- **Time:** `OSGetTime` and `mftb` come from a timebase clock at 40.5 MHz. In normal play it is derived from the host clock. In netplay and test runs it is derived from the frame counter so results are deterministic.
- Heaps and arenas (`OSAlloc`, `OSInitAlloc`, the game's own heap code) stay as guest code working on guest memory. Nothing changes there.

- **[Added] 32 minigame RELs create their own OS threads** and use them as coroutines with semaphores, so `OSCreateThread`, resume, suspend, cancel and the semaphore calls need correct scheduling from the start.
- **[Added]** Background loading and movie decoding run as idle-priority threads. Skipping the idle loop must not skip them.

### B2. Graphics: a GX renderer

**[Added] Two requirements from the hardware survey.** Pipe writes don't always go to the GPU: between `GXBeginDisplayList` and `GXEndDisplayList` (9 DOL and 14 REL sites) they must land in guest RAM. The panic and disc-error screens draw into the XFB with the CPU.

MP7 drives GX both through SDK calls and through **precompiled display lists in its asset files** (`GXCallDisplayList`). An API-only layer would therefore not be enough on its own. The renderer has to decode the GX command stream (BP/CP/XF register writes and draw primitives), whichever way it arrives.

| Option | What it is | Pros | Cons |
|---|---|---|---|
| **0. GXRuntime `gxcore`** (already vendored, added in review) | A GX renderer ported from Dolphin, on an Aurora fork with resolvers for guest display lists, arrays and textures | Already free of Dolphin's core and built for DolRecomp output | Its README reports about 11 FPS in matches and macOS testing only. Not tried with MP7 |
| **1. Extract Dolphin VideoCommon** as a standalone library, fed by a native write-gather-pipe buffer and display-list reads (recommended first) | Same TEV/shader generator, texture decoder, EFB/XFB copy handling, Vulkan/D3D12/D3D11/GL/Metal backends that render the game correctly today | Known-correct output for MP7, keeps every current graphics option (resolution, MSAA/SSAA, anisotropic filtering, scaling filter, backends, ubershaders, shader cache), license-compatible (GPL-2.0+) | Large codebase to separate from Core, and keeps some Dolphin-isms |
| **2. Aurora** (encounter/aurora, used by Metaforce) | A source-level GX/PAD compatibility layer on WebGPU (Dawn): D3D12/Vulkan/Metal/GL | Built for native ports, clean API-level design, MIT, has memory-card work (kabufuda) | API level: display lists and direct FIFO writes need extra decoding, it is less proven on Hudson's engine, and the graphics options would need reimplementing |
| **3. Custom RT64-style renderer** | A purpose-built renderer that reads the GX stream with high-level knowledge of the game (matrix and projection tracking) | Best for enhancements: native widescreen, frame interpolation, HUD placement | Most work, so a later phase |

**Recommendation:** time-box a trial of option 0 in Phase 0, since it costs little. Unless it proves fast and correct, ship with option 1 first, so correctness and the existing options carry over. Design the decoder interface so the backend can later move to an Aurora-style WebGPU path or a custom renderer (option 3). EFB copies, XFB copy to VI, and `GXDrawDone`/`GXSetDrawSync` tokens all become synchronous native calls with no FIFO timing. **[Corrected]** No EFB peek was found in the game's code (see 1b).

### B3. Audio: DSP and AX

- **[Checked]** The ucode is AX, CRC `0x3AD3B7AC`, which Dolphin's `AXUCode` handles. **[Corrected]** The library above it is MusyX, not Nintendo's AX library (see 1b).
- **Path 1 (recommended):** port Dolphin's AX ucode HLE (`AXUCode` voice mixing, ADPCM/PCM8/PCM16 decode, resampling, effects buses) into a standalone mixer. The CPU→DSP mailbox becomes a function call each 5 ms audio frame. ARAM is a plain 16 MB buffer, and `ARQ`/`ARStartDMA` become `memcpy`.
- **Path 2 (later, optional)** **[Corrected]**: HLE at the MusyX level (`snd*`, or the lower `sal*` layer). There are no `AXSetVoice*` calls to hook. MusyX does its own sequencing and voice handling, so this is much more work than Path 1.
- Output goes through **SDL3 audio** at 32 kHz with host resampling. Music streams run through MusyX (`sndStream*`) and need no special handling. Disc (DTK) streaming is unused (see 1b). Memory card unlock also runs a small DSP task, so replace the `CARD*` functions first or support both tasks.
- The **GameCube mic** (EXI slot B) becomes SDL3 audio capture feeding the HLE'd mic driver. It keeps the current push-to-talk bindings and the `--no-mic` flag.

### B4. DVD and file I/O

- HLE `DVDOpen`, `DVDFastOpen`, `DVDConvertPathToEntrynum`, `DVDReadAsyncPrio`, `DVDReadPrio`, `DVDGetCommandBlockStatus`, `DVDCancel` and the FST walkers. Reads come from `{data}/Game/files/`. Async reads complete on a host I/O thread and deliver their callback at the next safe point.
- Use the FST from `sys/fst.bin` so entry numbers match the disc exactly.
- Optionally add a `{data}/Mods/files/` overlay for file replacement mods, as N64Recomp's mod system does.

### B5. Memory cards

- HLE the CARD API (`CARDMount`, `CARDOpen`, `CARDRead`, `CARDWrite`, `CARDCreate`, `CARDDelete`, `CARDGetStatus` and so on). Saves are stored as **GCI files in a folder**, which matches today's Dolphin folder memory card format, so existing saves keep working with no migration.
- Reuse **kabufuda** (the GameCube memory card library from the Aurora/Metaforce ecosystem) or Dolphin's `GCMemcard` code for GCI parsing and checksums.
- Paths **[Corrected: `recomplauncher.json`]**: the manifest's `saves` lists `{data}/GC` and `{data}/StateSaves`, not `{data}/Saves/GC`. Keep writing to `{data}/GC` so existing saves and launcher backups keep working.

### B6. Input

- HLE `PADRead`, `PADControlMotor`, `PADReset` and `SIProbe`. Read SDL3 gamepads and the keyboard directly, keeping today's auto-binding (up to 4 gamepads, keyboard fallback on port 1) and the `GCPadNew.ini` bindings, or migrating them once.
- 8-player mode needs nothing extra: it is the game sharing 4 pads.

### B7. Video timing

- HLE `VIInit`, `VIConfigure`, `VISetNextFrameBuffer`, `VIFlush`, `VIWaitForRetrace` and the retrace callbacks. A host frame pacer drives retrace at 59.94 Hz, with or without VSync, and presents the XFB copy the renderer produced.
- The 60 FPS logic stays tied to retrace, as the README requires.

## 5. Workstream C: How existing features carry over

| Feature | Today | Native plan |
|---|---|---|
| **Graphics options** (resolution, aspect ratio, AA, anisotropic filtering, scaling filter, vsync, shader mode, backend, fullscreen, FPS in title) | Dolphin VideoCommon config | Same `config.ini` `[Video]` keys and values, so `recomplauncher.json` settings stay valid. With VideoCommon extracted, every option maps 1:1. If the backend later moves to WebGPU, `shader_mode` maps to pipeline-cache behaviour and `backend` drops D3D11/GL (the manifest would be updated then). |
| **16:9 widescreen** | Gecko code that edits recompiled code, so it runs on the JIT and is slower, and is off in netplay | **Native widescreen:** (a) widen the projection through a hook on `GXSetProjection`/`C_MTXPerspective` callers, and (b) move the HUD with native function hooks that port the Gecko code's logic to C. Both are toggled at run time, at full native speed. Because it is deterministic, it can be allowed in netplay when all players have the same setting. |
| **Netplay** | Dolphin NetPlay client/server (input lockstep over the emulator's determinism) | Keep the lockstep input model and the existing lobby UI (`mp7_netplay.cpp`, the `--netplay-menu`/`--netplay-host` flags, the UDP 2626 default). The determinism now comes from the runtime: a single-threaded scheduler, frame-derived timebase, interrupts delivered at deterministic safe points, fixed float flags and a handshake hash. **[Checked: `mp7_prepare.cpp`]** Modules are built with `-march=native`, so binaries differ between PCs. Hash the inputs (game files, generator version, semantic flags, patch set), not the built module. Desyncs are detected by hashing guest RAM every N frames. Saves are synced by sending the GCI files. Rollback is a later option because it needs savestates (see risks). |
| **Recomp Achievements** | `rl_ach_init("gc", ReadConsoleRam)` over Dolphin memory | Same calls, with `ReadConsoleRam` reading the guest MEM1 buffer directly. `rl_ach_frame()` runs on each VI retrace. Still a no-op without `RL_SESSION`. |
| **Gecko / AR patches** | Applied by Dolphin to RAM each frame. Code writes force the JIT. | **Patch compiler at prepare time:** data-only writes (`00`/`02`/`04` codes to data addresses) are still applied each frame by the runtime. Code writes and `C2` code inserts are applied to the DOL/REL image **before** recompiling (`C2` bodies become new native functions). Codes that target overlays use run-time addresses behind compare checks (see 1b), so each one must first be matched to its REL and offset. The patch set's hash is part of the module key, so changing patches rebuilds the module once, and the runner tells the player to run setup again. Common patches like widescreen become native options instead. |
| **Code mods (`.mgm`)** | ModernGekko mod ABI | Port the ABI (imports/exports, entry/return hooks, function patches) onto the new function table. Patched functions are resolved at load time, so they don't need a JIT. Existing mod packages need a rebuild against the new ABI version. |
| **Savestates** | Dolphin savestates | **[Corrected] Not necessarily lost.** With the dispatcher model in A3/B1 all game state is in guest memory and `CPUState`, so a snapshot also needs only the runtime's own state (renderer, mixer, pending I/O). Old Dolphin savestates won't load. If calls later become native with fibers, this stops being possible. Rollback netplay depends on it too. |
| **Automation / screenshots** (`--automation-dir`) | ModernGekko automation protocol | Re-implement on the new renderer (screenshot command, scripted pad input), because scripted testing depends on it. |
| **Rev 0 support** | Idle PC auto-detected, and the manifest tells players both revisions work | Function and relocation tables are per-revision. Until Rev 0 is done, change the input `help` text in `recomplauncher.json`. Ship Rev 1 first and add Rev 0 by signature matching once Rev 1 is complete. |

## 6. Workstream D: RecompLauncher integration rules

Taken from `RecompLauncher-Integration-Guide.md`. Each rule below says how it applies to the native build.

1. **Zero game files in Git or archives.** Commit only symbol/relocation metadata and per-game config. Recompiled C and the compiled module are produced on the player's PC under `{data}/Cache/recomp/` and `{data}/StaticRecompModules/`. The archive audit in `tools/package_release.py` keeps failing on `.dol`, `.rel`, `.iso` and similar files, and on any compiled game DLL/SO/DYLIB.
2. **Portable archives only.** No change.
3. **Write only under `{data}`.** Everything new (the module, the per-REL cache, GCI saves, shader cache, logs, the coverage report) goes under `{data}`, never `{install}`.
4. **No self-updater** when `RECOMPLAUNCHER=1`. No change.
5. **Opt-in behaviour only.** Standalone runs (`play.py`, `MP7Recomp.exe`) must behave the same. Keep the old flags as accepted no-ops (for example `--allow-interpreter`).
6. **Never invent `dumps` hashes.** No change.
7. **`recomplauncher.json` at the top level of every archive.** No change.

**Changes to the `prepare` contract** (this matters most, because the JIT fallback goes away):

- `prepare` now recompiles `main.dol` **and all 129 RELs**. Keep the progress protocol: one `progress <0..1> <label>` line per stage, flushed (for example "Recompiling boards (37/129)"). Compiler output goes to `{data}/Logs/`.
- **Offline setup must still produce a playable game.** Without the JIT there is nothing to fall back on if Zig can't be downloaded. **Bundle Zig in the release archive** (the "approach 2" that `docs/superpowers/specs/2026-12-13-portable-static-recomp-design.md` already costed at about 50–60 MB per platform). Keep downloading as a fallback only.
- **`prepare.done`** should add `{data}/StaticRecompModules/gGP7E01_recomp.{dll,so,dylib}` (or a `module.ok` stamp, since `done` can't list platform variants), so a failed compile re-runs setup instead of launching a game that can't start.
- **Update idempotency:** when re-run without `--game`, extend the existing stamp (`kModuleBuildStamp` in `tools/mp7_prepare.cpp`) with the runtime ABI version, generator version and patch-set hash, compare it, and rebuild from `{data}/Game` if it changed. Print `progress 1.000 Already set up` only when the module is current. `keeps_copy: true` already keeps the extracted disc available for this.
- **Crash/cancel recovery:** build in `{data}/Cache/recomp.building/`, delete a stale one at startup, and swap the module in with an atomic rename once it links.
- **Wrong input:** unchanged (`wrong-input game Expected USA Mario Party 7 (GP7E01) …`). Add a clear message for an unsupported revision until Rev 0 is done.
- **[Checked: timed run]** Generating C for all 129 RELs took about 16 seconds on the development PC, so nearly all of the extra setup time will be compiling.
- **Compile time:** the RELs hold about 5 times as much code as `main.dol` (see 1a), so a full build takes several times longer than today's. Measure it in Phase 1. Keep the 1024-instruction chunks and parallel `zig cc`, and consider caching per-REL objects so a patch change only rebuilds affected modules.

**Runner and manifest changes:**

- Add `exit_codes` entries, for example `"3": "Native game code is missing or out of date. Run setup again."` and `"4": "The game reached code that wasn't recompiled. Please report the address in the Logs folder."`
- Remove `--allow-interpreter` from `start.args` once the runner accepts it as a no-op.
- `system` requirements: Vulkan 1.1 / Metal 2 stay the same for VideoCommon backends.
- Settings ids and `config.ini` keys stay the same. Add a `widescreen` hook option under `Display` only if its behaviour differs from `aspect_ratio: 16:9`.
- Pre-release checklist (Section 7 of the guide), unchanged and enforced in CI: schema validation, clean-archive audit, fresh `prepare`, update re-run, wrong-input test, direct play with **clean exit 0**, standalone run, Linux path trace and the self-update check. Also keep the Windows gotcha: no redundant `SDL_Init`/`SDL_Quit` cycle before Vulkan init.
- Release CI matrix: `windows-latest`, `ubuntu-24.04`, `macos-15`. macOS arm64 gains the most, because native code replaces JITARM64.

## 7. Phased milestones

The strategy is incremental replacement ("strangler"): each phase ships a playable build, and Dolphin pieces are removed only when their native replacement plays the same as the old hybrid build in the owner's testing.

### Phase 0: Inventory and baseline (about 2 weeks)
- **Done:** JIT counter and `--coverage-report`, REL inventory, symbol cross-check, hardware register and EFB survey, and the inventory in [`phase0/inventory.md`](phase0/inventory.md).
- **Skipped by the owner:** the recorded regression corpus.
- **Moved to the start of Phase 1:** the `bootDll` proof of concept and the symbol converter. **Moved to before Phase 3:** the GXRuntime trial.
- **Exit:** met. The written inventory covers SDK functions used, the REL list with sizes, indirect-call sites and jump tables.

### Phase 1: Full code coverage inside the current host (recommended first phase, about 4–6 weeks)
- REL recompilation (A2, built on DolRecomp's existing REL support), the function-pointer table (A3), the Gecko patch compiler (Workstream C), and a `--no-fallback` runner mode that treats any JIT entry as an error.
- Dolphin still provides GX, DSP, DVD and the other hardware, so only one variable changes.
- **Exit:** boot to credits, every board, every minigame, 8-player mode, the mic games and save/load all run with **zero JIT entries**. 16:9 runs at full native speed. The owner's comparison with the hybrid build finds no differences.
- **Why first:** it is the largest correctness risk, it can be tested against the known-good Dolphin hardware layer, and players get a visible win right away (fast widescreen, faster boards and minigames). Everything after it assumes complete coverage.

### Phase 2: HLE the SDK in place (about 6–8 weeks)
- Using forced function patches inside ModernGekko, replace DVD → host files, CARD → GCI folder, PAD/SI → SDL3, EXI mic → SDL3 capture, and the OS time and alarm functions. Dolphin's GX and DSP stay.
- **Exit:** the game plays the same as the hybrid build with those Dolphin devices disabled or unused. Saves from today's build load.

### Phase 3: The native host, GP7Runtime (about 8–12 weeks)
- New host executable with no Dolphin `Core`/`PowerPC`/`CoreTiming`: guest memory, the scheduler (B1), interrupts at safe points, VI pacing (B7). Check GXRuntime's device and HLE code for reuse before writing new code.
- Extract VideoCommon as a library (B2 option 1), fed by the native write-gather-pipe buffer. Port AX HLE as a standalone mixer (B3).
- **Exit:** the full game plays with the Dolphin core removed from the link. Performance is at or above Phase 1, and it plays the same as the hybrid build.

### Phase 4: Feature parity and release (about 4–6 weeks)
- Graphics options wired up, native widescreen hooks, netplay on the deterministic runtime (2-instance loopback test in CI), achievements, the mod ABI port, automation, and the RecompLauncher manifest/`prepare` changes (Section 6), with Zig bundled.
- **Exit:** the whole pre-release checklist passes on the unpacked archives for all 3 OSes, and a public release goes out.

### Phase 5: Optional renderer modernization and enhancements
- An Aurora-style WebGPU backend or a custom renderer (B2 options 2/3), frame-boundary savestates, rollback netplay, Rev 0, file-replacement mods and texture packs.

The timings assume one main developer working steadily. Phases 2 and 3 overlap somewhat.

## 8. Risks and mitigations

| Risk | Impact | Mitigation |
|---|---|---|
| Missed functions or jump tables in RELs | Crash on rare paths (some minigames, results screens) | Coverage report, strict `--no-fallback` testing, per-REL config overrides, release builds report the address instead of crashing silently |
| Relocation edge cases (`R_PPC_ADDR16_HA` pairs split across blocks, BSS allocated apart from the module; cross-REL imports and `OSLinkFixed` don't occur in MP7) | Wrong addresses in REL code | Resolve from the relocation table at generate time, not by pattern matching, and test each REL in isolation |
| SDK functions inlined or statically linked in game code, or direct MMIO writes outside the SDK | HLE misses some hardware access | Phase 0 MMIO census, plus an MMIO trap layer in dev builds that logs any `0xCC00xxxx` access |
| Native calls break `HuPrc` process switches | Crashes everywhere, since the whole game runs on `HuPrc` | Keep the dispatcher model until full coverage passes, and treat native calls as a separate, measured optimization |
| `fallback=0` read as "no JIT" | Coverage gaps ship unnoticed | Add a JIT entry counter before using any zero-JIT exit test |
| Thread and interrupt semantics (preemption by alarms, priority inversion) | Hangs or wrong ordering | Safe-point polling on back-edges, a model checked against Dolphin traces, the known idle loop |
| Float accuracy (paired singles, estimates, fused multiply-add) | Physics/RNG drift, netplay desync | Keep DolRecomp's accurate helpers and fixed compile flags, and compare behaviour with the hybrid build |
| EFB/XFB copy behaviour and format changes | Missing effects or broken minigames | Start from VideoCommon (known correct) and test the effects that need `EFBEmulateFormatChanges` |
| Netplay determinism without the emulator | Desyncs | Frame-derived timebase, single-threaded scheduler, input hash in the handshake, periodic RAM hash |
| Old savestates stop loading | Regression for players who use them | Say so in the release notes, and keep the dispatcher model so new savestates stay possible |
| Longer setup compile on the player's PC (about 6 times today's code volume) | Slow first setup | Per-REL object cache, parallel builds, accurate progress lines, a measured budget (target under 10 minutes on a 4-core laptop) |
| Offline setup with no fallback | Game can't start | Bundle Zig and add a clear exit code |
| Licensing | Distribution problems | Dolphin code is GPL-2.0+ and the project is GPL-3.0 (compatible). Aurora and kabufuda are MIT (compatible). Commit decomp-derived symbols only as metadata, never code or assets. |
| Mod ABI break | Existing `.mgm` mods stop loading | Version the ABI and publish a migration note |

## 9. Open-source projects to reuse or study

| Project | Use |
|---|---|
| [DolRecomp](https://github.com/ExpansionPak/DolRecomp) (GPL-3.0) | The current PowerPC→C generator. It already reads RELs. Extend it with relocation-aware output, duplicate module IDs and the strict no-fallback mode. |
| [ModernGekko / RecompCore](https://github.com/ExpansionPak/ModernGekko) (GPL-3.0, Dolphin-derived) | The host for Phases 1–2. Source of the mod ABI, the automation protocol and the netplay session code to port. |
| GXRuntime (GPL-3.0+, vendored in `lib/ModernGekko/vendor/dolphin/GXRuntime`) | A Dolphin-free runtime for DolRecomp output. Candidate base for Phase 3, not proven with MP7. |
| [Dolphin](https://github.com/dolphin-emu/dolphin) (GPL-2.0+) | VideoCommon and its backends, AX/DSP HLE, `GCMemcard`, and the accuracy reference for paired singles and estimates. |
| [decomp-toolkit (dtk)](https://github.com/encounter/decomp-toolkit) | DOL/REL analysis, function and jump-table detection, SDK signatures. |
| [mariopartyrd/marioparty7](https://github.com/mariopartyrd/marioparty7) and its sister projects [MP4](https://github.com/mariopartyrd/marioparty4), MP5 and MP6 | Symbols, splits and REL layout for MP7, and the shared Hudson engine. MP4 has an early native PC port; study how it replaced the SDK. **[Checked] The decomp's DOL and REL hashes match the local Rev 1 disc (see 1b).** |
| [Aurora](https://git.axiodl.com/encounter/aurora) (from Metaforce) | A GX/PAD compatibility layer on WebGPU/Dawn (D3D12/Vulkan/Metal/GL). Candidate backend for Phase 5. Its memory-card work (kabufuda) is useful for B5. The Twilight Princess PC port team (Dusk, MIT) appears to maintain a fork. |
| [N64Recomp](https://github.com/N64Recomp/N64Recomp) + [N64ModernRuntime](https://github.com/N64Recomp/N64ModernRuntime) | Design reference for relocatable overlays, the function lookup table, the thread scheduler ("ultramodern", host threads rather than fibers), the mod system and the RecompLauncher-style UX. |
| [RT64](https://github.com/rt64/rt64) | Renderer ideas: high-level widescreen, matrix tracking, frame interpolation (N64-specific, so ideas only). |
| [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) / UnleashedRecomp, [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) | The closest CPU match (PowerPC→C++): jump-table detection, mid-assembly hooks, guest memory with byte swapping, kernel/SDK HLE structure. |
| SDL3, Zig, [RecompAchievements](https://github.com/elripalda/RecompAchievements) | Already in use. They stay. |

## 10. Next concrete steps (Phase 1 start)

1. **Done.** Write the converter from the decomp's `symbols.txt` to a map DolRecomp can read. Fix the `BranchComChoiceGet` size and add an address suffix to the four duplicate names.
2. **Done**, with `bootmp7Dll.rel`, because the game never loads `bootDll.rel` at boot. Recompile one REL end to end with relocation-aware output, as the proof of concept for A2.
3. **Load tracking done** (see `HANDOFF.md`). All 129 RELs compile and pass the offline test. Three have run in the game.
4. **Done** (`STATICRECOMP_NATIVE_SPR=1`). Handle the interpreter-hook instructions. The cache functions never reached the interpreter, only the SPR moves did. The low-memory exception vectors are native too.
5. **Done**, and it passes from boot to the main menu. Add the `--no-fallback` runner mode. Pass means `jit_blocks=0`.
6. **Done** (see `HANDOFF.md`). Connect `tools/gecko_patches.py` to the recompiler, so that 16:9 no longer needs the Gecko handler.
7. **Not needed, apart from the miss rule, which is done.** Build the function-pointer table (A3). The dispatcher's flat index already reaches every instruction address. `--no-fallback` now stops before a missing target runs.
8. Build the overlay library during setup, opt-in, and shorten its link step.

## 11. Agent handoff protocol

Work on this project can move between agents, for example when one reaches a usage limit. The shared state lives in one file: **[`docs/HANDOFF.md`](HANDOFF.md)**. Every agent reads it and keeps it current.

**Sections, in order:** Rules, Current status (phase, in progress, next steps, blockers, last updated time and agent), Uncommitted files changed, Decisions, Open questions, and an append-only Log at the bottom.

**When to update:**

- At the start of a session, read the whole file before doing any work.
- After each meaningful step and before ending a session, update Current status and add to the Log.
- If a usage limit is close, update it immediately, before anything else.

**Rules for every agent:**

- Add one Log entry per work session, newest at the bottom, with the date, the agent and the files touched. Never rewrite or delete another agent's entries.
- Record every uncommitted file you changed, and check that list before editing the same files.
- Don't run `git checkout`, `stash`, `reset` or `pull`. This checkout holds uncommitted work.
- Follow the repository rules: zero game files in Git, and the RecompLauncher rules in section 6.
- Load the skills the task needs: `gamecube-static-recomp` first, then `reverse-engineer-anything` and `matcher` if needed. An agent that can't load skills should read their `SKILL.md` files instead.
- Name agents neutrally, for example `agent: primary` or `agent: gemini`.

## Compile time

Measured 2026-12-14 with Zig 0.14.0, 8 workers on a shared 16-thread PC: main module 9 s lift, 316 s compile, 52 s link; overlays 3,229 files, 3,404 s wall, 10,918 s CPU; library link about 8 minutes. The owner asked for a faster compile with the same quality. Measure before changing anything: per-file times (largest files first), -O2 vs -O3 and in-game frame rate, chunk size, link time and how busy the threads stay. Candidates: schedule the largest files first, split the biggest chunks, compile the shared runtime once, cache objects by content hash across setup runs. Every change must pass `tests/test_overlays.py`, `tests/test_overlays_fpu.py --strict` and a frame-rate comparison.

**Result 2026-12-15:** turning off GVN's memory-dependence analysis (`-mllvm -enable-gvn-memdep=false`) cut the compile's CPU time by 44% (overlays 9,370 → 5,014 s, main module 1,611 → 1,100 s) with both overlay tests passing and equal unthrottled game speed. It is now setup's default. Smaller chunks (512 instructions) and other -O levels gave nothing; `zig cc` compiles -O1 to -O3 as clang -O2.
