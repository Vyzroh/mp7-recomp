# Agent handoff: Mario Party 7 full static recomp

This is the shared state for every agent working on this project. The plan is [`full-static-recomp-plan.md`](full-static-recomp-plan.md).

## Rules

1. Read this whole file before doing any work.
2. Update **Current status** and add to the **Log** after each meaningful step and before ending a session. If a usage limit is close, do it immediately, before anything else.
3. Add one Log entry per work session, newest at the bottom, with the date, the agent and the files touched. Never rewrite or delete another agent's entries.
4. List every file you change and leave uncommitted under **Uncommitted files changed**. Check that list before editing the same files.
5. Don't run `git checkout`, `stash`, `reset` or `pull`. This checkout holds uncommitted work that would be lost.
6. Never put game files in Git or in release archives: no disc images, DOLs, RELs, assets, generated C or compiled game modules.
7. Follow the RecompLauncher rules in section 6 of the plan. The main ones: write only under `{data}`, no self-updater, and never invent dump hashes.
8. Load the skills the task needs: `gamecube-static-recomp` first, then `reverse-engineer-anything` and `matcher` if needed. They are installed in the skills folder of the owner's user profile. If you can't load skills, read their `SKILL.md` files.
9. Name agents neutrally, for example `agent: primary` or `agent: gemini`.

## Current status

- **Updated:** 2026-12-15 06:35 UTC, agent: primary. Work stopped here at the owner's request (usage limit); nothing of mine is left running except the new-host batch below, which writes its own results.
- **Builds:** allowed without asking. One heavy build at a time (take a lock folder first if another build may run), at most 8 workers. Other projects compile on the same PC: no builds or new-host tests during a batch.
- **Phases:** 0, 1, 2 done (owner's play-test against `dist/MP7Recomp-hybrid-2026-12-13` still to do). Runner with `--native-io all`: 120 of 120 native (`work/native-test/batch-all`, `batch-all-rerun`, `batch-all-m753`). Phase 3: see "How to continue".
- **Swapped in 2026-12-15:** module `build/mod/GP7E01/…-ef984a0833c98449`, overlay library and `build/overlays/generated`/`patched`, `build/mg/dolrecomp.exe` (old ones in `build/swap-backup-2026-12-15`). Runner rebuilt 00:15 local with `mp7_start_at_core.cpp`.
- **Never touch:** `dist/MP7Recomp` and `dist/MP7Recomp-hybrid-2026-12-13`. No git checkout/stash/reset/pull/commit/push.

### How to continue

Building: run `cmake --build build/mg --target <target> -j 8` inside the Visual Studio build environment, for example `python -c "import setup; setup.run_in_build_env([['cmake','--build','build/mg','--target','gp7-native','-j','8']])"` from the repository root (add `['cmake','build/mg']` first to reconfigure). Hold the shared lock folder while building, if the previous session's one is still in use. `build/mg` is configured with `GP7RUNTIME_WITH_GP7VIDEO=ON`.

**Update 2026-12-15, after the stop:** the new-host pass finished on its own: **120 of 120 ran natively** on `MP7NativeHost` (Vulkan, boards at 5 game minutes), `work/native-test/host-all/summary.csv`. Step 1 below is done; start at step 2.

0. **For the next agent (for example Gemini):** read this file, then follow these steps in order and add a Log entry after each one (Rules above). Saved partial result of the new-host pass: `work/native-test/host-all-partial-0635.txt`, 54 entries, all native; one line per entry with result and overlays; each entry's log is `work/native-test/host-all/<entry>.log`. The entries not in that file still need a run, unless the full `host-all/summary.csv` exists.
1. **Result of the last new-host pass:** `work/native-test/host-all.log` and `summary.csv` (boards at 5 game minutes for this pass only, by the owner; the default stays 15). At 06:35 UTC: 50 of 120 done, all native. Re-run failures alone: `python tools/run_coverage_batch.py --host native --jobs 2 --folder work/native-test/host-rerun <entries>`.
2. **Build `gp7-native`** (code written after that pass started, not compiled yet): `src/window_sdl.cpp/.hpp` (SDL3 window, gamepads to ports 1-4, keyboard on port 1), `--window`, `--unthrottled`, `--gpu-thread` (`video_gp7.cpp`: gp7video dual-core plus a 1 kHz `GpuMaySleep` event), pacing with re-basing after stalls (`core.cpp` `OnField`). Fix compile errors.
3. **GPU thread first:** compare speed of `--gpu-thread` against the default with one minigame (`--start-at m701 --start-players 0 --video Vulkan`); 8 games at once run at 0.82x real time and the CPU is the limit (75-80%). If faster and stable, make it the default when not `--deterministic` and pass `--gpu-thread` in `run_coverage_batch.py --host native`.
4. **Window and input:** `MP7NativeHost --game work/game --module <newest build/mod module dll> --native-overlays build/overlays/native/gGP7E01_overlays.dll --user-dir <new folder> --video Vulkan --window`. Check: picture, a controller, keyboard, 59.94 Hz pacing (no catch-up after a stall), closing the window. Never open the real microphone (mic stays off in the native host).
5. **Full new-host pass** with the 15-minute board limit: `python tools/run_coverage_batch.py --host native --jobs 8 --folder work/native-test/host-all2`. Compare with `work/native-test/batch-all`.
6. Then: audio step 6 (native AIInit/ARInit/DSPInit, hooks `__OSInitAudioSystem` 8009F5E8 and `__OSStopAudioSystem` 8009F7A4), the `__CARDUnlock` guard in `mp7_hle_card.cpp`, netplay and 16:9 on the new host, Stage B fallback removal once the owner signs off Phase 2, then Phase 4 (launcher, packaging, the new host as the shipped program).

Tests after code changes: `python -m unittest discover -s tests`, `tests/test_overlays.py`, `tests/test_overlays_fpu.py --strict` (after a library rebuild), `python tools/verify_clean_repo.py`; regenerate `patches/` after submodule edits (git diff of each submodule into its patch file).

Owner's manual test list (not done yet): play against the hybrid build (boards, minigames, 8-player, mic games with a real mic, save/load, 16:9, netplay with native overlays), Easy Setup from a clean install with Zig, a real controller with rumble.

Native host facts: default `--native-io all,audio` (without audio the game waits in `salInitDsp`); `--start-at`, `--automation-dir`, `--replay <script> --shots <folder>`, `--deterministic`; alerts go to stderr as `[alert]` and give exit code 9; exit code 5 = start-at not reached. Debug env: `GP7_THREADS`, `GP7_VI_LOG`, `GP7_DSP_LOG`, `GP7_VIDEO_LOG`, `GP7VIDEO_STATS`, `GP7AUDIO_LOG`, `MP7_DISC_TRACE`.

## Uncommitted files changed

Changed by this project's work:

- `docs/full-static-recomp-plan.md`, `docs/HANDOFF.md`, `docs/phase0/` (new, untracked)
- `tools/mp7_run.cpp` (chooses between recompiled and Gecko 16:9; added `--coverage-report`, `--native-overlays`, `--no-fallback`, `--replay`, `--replay-out`, `--start-at` and `--start-players`; it also holds earlier edits from other work)
- `tools/mp7_replay.cpp`, `tools/mp7_replay.hpp`, `tools/replay_run.py`, `tests/replay/boot_to_menu.txt` (new, untracked)
- `tools/mp7_start_at.cpp`, `tools/mp7_start_at.hpp` (new, untracked)
- `CMakeLists.txt` (adds the new `tools/mp7_*.cpp` files to the runner and to the setup helper)
- `tools/mp7_hle.cpp`, `mp7_hle.hpp`, `mp7_hle_options.hpp`, `mp7_hle_card.cpp`, `mp7_hle_disc.cpp`, `mp7_hle_mic.cpp`, `mp7_hle_pad.cpp`, `mp7_hle_restart.cpp`, `mp7_hle_time.cpp` and `config/hle_functions.txt` (new, untracked)
- `lib/ModernGekko/tools/frontend_config.*`, `moderngekko_port.cpp` and `port_command_line.hpp` (settings `native_overlays` and `native_io`; `--hook-list`), in `patches/moderngekko-perf.patch`
- `tools/gecko_patches.py`, `tests/test_gecko_patches.py`, `tests/test_overlays.py`, `tests/test_overlays_fpu.py` (new, untracked)
- `tools/play_native.py`, `tools/run_coverage_batch.py`, `docs/play-checklist.md` (new, untracked)
- `tools/symbols_to_map.py`, `tools/build_overlays.py`, `tools/overlays/CMakeLists.txt` (new, untracked)
- `lib/ModernGekko/src/runtime/dolphin_runtime.cpp` and `patches/moderngekko-perf.patch` (only the two exit fixes; the rest of both files is other work)
- `patches/dolrecomp-rel.patch` (new, untracked). DolRecomp is a submodule of its own, so its changes need their own patch
- `setup.py` and `.github/workflows/release.yml` (one entry each, to apply that patch)
- In `lib/ModernGekko/vendor/dolphin/DolRecomp/src`, all carried by `patches/dolrecomp-rel.patch`: `analysis/code_section.h`, `app/cli.c`, `app/cli.h`, `app/main.c`, `app/pipeline.c`, `backend/emitter.c`, `backend/emitter.h`, `cpu/cpu.c`, `frontend/container/rel.c`, `frontend/container/rel.h`, `frontend/decoder.h`
- `patches/dolphin-perf.patch` (regenerated, now includes the coverage and overlay code)
- In `lib/ModernGekko/vendor/dolphin`, all carried by `patches/dolphin-perf.patch`:
  - `Source/Core/Core/CMakeLists.txt`
  - `GXRuntime/src/core/cpu.c`, `cpu_interpreter_float.c` and `module-template/module.exports` (host hook, rounding)
  - `Source/Core/Core/PowerPC/StaticRecomp/StaticRecompHle.cpp` and `.h` (new)
  - `Source/Core/Core/PowerPC/StaticRecomp/StaticRecompCoverage.cpp` and `.h` (new)
  - `StaticRecompOverlays.cpp`, `StaticRecompOverlays.h` and `StaticRecompOverlayABI.h` in the same folder (new)
  - `StaticRecompLockstep.cpp` and `.h` (also checks overlay code)
  - `StaticRecompCore.cpp`, `.h`, `_Run.cpp`, `_Hooks.cpp` and `_SMC.cpp` in the same folder
  - `Source/Core/Core/HW/EXI/EXI.cpp`, `EXI_DeviceIPL.cpp` and `.h` (replay clock, off by default)
- `docs/phase3/guest-os.md` (new). Native SPR and cache instructions: `DolRecomp/src/backend/emitter.c` and `DolRecomp/tests/cmake/codegen_compile.cmake` (in `patches/dolrecomp-rel.patch`); `StaticRecompCore.cpp`, `.h` and `_Hooks.cpp` (in `patches/dolphin-perf.patch`)
- `tools/gp7video/` (new, untracked: native video library without Dolphin Core, its tests and link map check) and `docs/phase3/graphics.md` (new)
- New 2026-12-15 (primary): `tools/mp7_start_at_core.cpp/.hpp` (new; `mp7_start_at.cpp` now an adapter; added to `CMakeLists.txt`), `tools/run_coverage_batch.py` (`--host native`, `--video`, `--board-seconds`), `tools/gp7runtime/src/audio_gp7.*`, `window_sdl.*` (new), `main.cpp`, `core.*`, `devices.*`, `native_host.*`, `video_null.cpp`, `video_gp7.*`, `tools/gp7runtime/CMakeLists.txt`, `tools/gp7video/src/video_core.cpp` (`GP7VIDEO_STATS`), top-level `CMakeLists.txt` (gp7runtime/gp7video/gp7audio subfolders), `licenses/zig/` (zlib, zstd), `tools/package_release.py`, `tests/test_prepare_overlays.py`, `setup.py` (Rev 1 check)
- `docs/phase3/host-and-timing.md` (new). Host seam: `tools/mp7_host.hpp`, `tools/mp7_dvd_math.hpp` (new, untracked); `tools/mp7_hle*.cpp/.hpp` changed to it; `StaticRecompHle.cpp`/`.h` reduced to a forwarder (in `patches/dolphin-perf.patch`). Native host: `tools/gp7runtime/` (new, untracked, own `CMakeLists.txt`)

After editing anything in the submodules, regenerate the matching file in `patches/`. A clean checkout gets those changes only from the patches.

Already modified before the review. They belong to other work, so don't revert them:

- `README.md`
- `config/GameSettings/GP7E01.ini`
- `docs/superpowers/specs/2026-12-13-portable-static-recomp-design.md`
- `lib/ModernGekko` (changes inside the submodule, including its nested `vendor/dolphin`)
- `patches/moderngekko-perf.patch`
- `StaticRecompCore_Sync.cpp` and `PlatformWin32.cpp` in `vendor/dolphin` (already part of `dolphin-perf.patch`)
- `recomplauncher.json`
- `setup.py` (except the `dolrecomp-rel.patch` entry)
- `tools/mp7_prepare.cpp`
- `tools/mp7_run.cpp` (the edits other than the options listed above)

## Decisions

These are the plan's current choices. The owner hasn't signed off on each one separately.

| Date | Decision | Why |
|---|---|---|
| 2026-12-14 | Replace Dolphin piece by piece, with full code coverage first (Phase 1) | Each phase stays playable and can be tested against known-good hardware emulation |
| 2026-12-14 | Extend DolRecomp's REL support instead of writing a new REL recompiler | It already converts all 129 RELs one at a time. It lacks relocation-aware output and support for duplicate module IDs |
| 2026-12-14 | Identify RELs by file name and SHA-1 | Every REL has module ID 1 |
| 2026-12-14 | Keep the dispatcher model, with no fibers at first | Hudson's `HuPrc` processes switch stacks with `gcsetjmp`/`gclongjmp`, which native host calls would break. It also keeps savestates possible |
| 2026-12-14 | Port Dolphin's AX ucode HLE for audio | The game's ucode is AX, CRC `0x3AD3B7AC`. The library above it is MusyX, so there are no Nintendo AX calls to hook |
| 2026-12-14 | Use Dolphin's VideoCommon for graphics first, after a short trial of GXRuntime's renderer | VideoCommon is known to render this game correctly. GXRuntime is already vendored but reports low speed |
| 2026-12-14 | No recorded regression corpus | Owner's decision: they test against the old hybrid build themselves |
| 2026-12-14 | Overlays go into their own library, not into the main module | The main module, its ABI and existing installs stay unchanged while this is opt-in |
| 2026-12-14 | Keep one handoff file, `docs/HANDOFF.md` | The owner asked for a single file |
| 2026-12-15 | No hybrid build and no JIT fallback in the finished product; a failed native compile in setup is a setup error with its cause in `{data}/Logs` | Owner's decision. The fallback stays only as a development aid until Phase 2 is done and is removed in Phase 3 |
| 2026-12-15 | Make the setup compile faster without lowering quality: measure first, keep -O2 or better, pass both overlay tests and a frame-rate comparison | Owner's request. Setup takes about 1 hour on a shared 16-thread PC |
| 2026-12-15 | Phase 3 ran with 5 helpers in parallel (owner's "swarm it"); after their current tasks, no new helper rounds: the primary agent continues, with at most one helper for a clearly separate piece | Owner's request |
| 2026-12-15 | Rev 1 only for now: setup rejects Rev 0 with a wrong-input message; README and manifest say Rev 1 only | Owner's decision on a card. Everything (addresses, hook list, overlay tables) is built for Rev 1. Rev 0 support is possible future work |
| 2026-12-15 | Builds need no OK; one heavy build at a time, at most 8 workers, none during a batch | Owner (00:13 UTC); other projects share the PC |
| 2026-12-15 | Setup compiles with `-mllvm -enable-gvn-memdep=false`: 44% less CPU time, same quality | Owner asked for a faster compile that keeps quality |
| 2026-12-15 | Boards keep the 15-game-minute limit in every batch, the native host included | Owner's answer on a card (06:08 UTC): more minigames per board are covered |
| 2026-12-15 | Ship the zlib 1.3.1 and zstd licences under `licenses/zig/` | Both are built into `zig.exe`, and Zig's download lacks their texts. Owner approved the download |

## Open questions

Answered in the 2026-12-14 review (details in section 1b of the plan):

- **Which revision does the decomp target?** Its DOL hash and all 129 REL hashes match this disc, which is revision 1. Its README says "Rev 0", so ignore that label.
- **Which DSP ucode?** AX, CRC `0x3AD3B7AC`, driven by MusyX.
- **How does the overlay loader work?** `omOvl*` → `omWatchOverlayProc` → `omDLLStart` → `omDLLLink` → `OSLink`. From the code, only one overlay is linked at a time.
- **Is disc audio streaming unused?** Yes, from static analysis. The only callers are stubs that nothing refers to.
- **What are the 3,000 unknown REL words?** AltiVec instructions in two unused compiler helpers. Harmless.

Still open:

1. Does only one overlay stay linked through the whole game? Confirmed at run time from boot to the main menu (three overlays, never two at once).
2. Does the native code of the RELs run correctly? All but `bdresultdll` and the unreachable `bootDll`, `m787dll`, `motchk2Dll`, `safdll`, `sequencedll` and `test8dll` have run in the game without a miss, and the offline tests find only the four known floating-point differences. How it looks, sounds and plays still needs the owner's comparison.
3. ~~Do hooked functions stay native, or does the whole chunk fall back to the JIT?~~ They stay native with `--hook-list`, see "Native replacements for the console library". A mod's `host_call` still sends its chunk to the JIT.
4. Is GXRuntime usable for this game, in speed and correctness, on Windows?
5. ~~Which REL does each overlay-targeting widescreen code patch, and at what offset?~~ Answered: `tools/gecko_patches.py` lists them, see "Widescreen code as static patches".
6. How long does a full build with all RELs take on a 4-core laptop? It takes 20 minutes on a 16-thread desktop, and the link alone needs 7 minutes or more and over 2 GB of memory.
7. ~~Why does the runner sometimes exit with `0xC000041D` when it closes?~~ Answered, see "Exit crash and exit hang". Fixed with the owner's approval.

## Log

Append only, newest at the bottom.

### 2026-12-14, agent: primary

- Drafted the full static recomp plan.
- Reviewed it read-only against the checkout, the extracted disc, the recomp skill and the public decomp. Added section 1b with the findings, and corrected the REL, thread, audio, graphics, netplay, savestate, save-path and risk sections.
- Main corrections: DolRecomp already reads RELs, `setjmp`/`longjmp` is the game's main scheduler, audio is MusyX on an AX ucode, `fallback=0` doesn't prove that no JIT ran, saves live in `{data}/GC`, and GXRuntime was missing from the plan.
- Added the agent handoff protocol to the plan and created this file.
- Files touched: `docs/full-static-recomp-plan.md`, `docs/HANDOFF.md`. No code changes, and no Git commands that change state.

### 2026-12-14, agent: primary (Phase 0 start)

- Added a fallback JIT block counter (`jit_blocks=`) and an opt-in `--coverage-report <path>` runner option. It names overlays by matching section sizes against the player's own REL files, because every REL has module ID 1.
- First result, boot to the main menu in 100 seconds: `fallback=0`, but 790,373 JIT blocks were entered. So the old counter hid all overlay execution, as the review predicted.
- JIT code there came from three overlays (`bootmp7Dll`, `fileseldll`, `mdsel7dll`), the exception vectors in low memory, and one `main.dol` function entered by physical address at boot (`0x800A2E74`). It took 0.13% of the counted guest cycles. That figure covers menus only and counts idle time as native.
- Native code also hands 21 `main.dol` instructions to the interpreter, about 15 million times in the same run. Most are cache operations in the SDK's cache functions.
- Checked that a run without the option creates no report, and that the option refuses to run without a recompiled module.
- Files touched: see "Uncommitted files changed".

### 2026-12-14, agent: primary (Phase 0 finished)

- Merged two read-only surveys into `docs/phase0/inventory.md` and corrected the plan. A separate script re-counted the main claims and agreed.
- Main corrections: DolRecomp has no jump-table detection, 304 `main.dol` instructions go to the interpreter hook, 32 minigame RELs create OS threads, pipe writes can be redirected to RAM, and disc streaming is dead code.
- Started a replay tool for the regression corpus. The owner then skipped the corpus, so recording stopped. The recordings and the tool's state are listed above.
- The exit crash `0xC000041D` happened in several more runs and is still not diagnosed.
- Files touched: see "Uncommitted files changed".

### 2026-12-14, agent: primary (Phase 1 start: symbols and native overlays)

- Deleted the recordings at the owner's request and made the `dist/MP7Recomp-hybrid-2026-12-13` copy.
- Symbol converter: 8,952 DOL functions and 37,149 REL functions convert with no overlaps, all inside executable sections. DolRecomp reads the DOL map, and the generated C is the same as without it.
- Native overlays, described above. `bootDll.rel` was the planned trial, but the game doesn't load it at boot. Nothing requests its number (2) as a constant, so it looks like a leftover. It was compiled, and `bootmp7Dll.rel` was used for the run instead.
- Result from boot to the main menu with `bootmp7Dll`, `fileseldll` and `mdsel7dll` native: no JIT entry and no interpreter fallback in any overlay (1,472 distinct entry points before). What was left after that: 7 entry points in low memory, one `main.dol` function entered by physical address, and 21 `main.dol` instructions handed to the interpreter. All of them run natively now.
- Lockstep against the interpreter: no register or memory difference in overlay code. 11 entry points differ only in FPSCR status bits, and `main.dol` code has the same difference at 76.
- Low-memory code: no lockstep difference at any physical address. With a wrong expected value for vector 0x500, the runtime reported the mismatch and used the JIT.
- One bug found and fixed on the way: Dolphin's MSR kept "translation off" after a native exception vector, and the next FIFO write read memory with it. The dispatcher now updates it after each real-mode dispatch.
- SPR moves: both paths ran side by side for over 4,000 instructions with equal registers, timing and exceptions (temporary check, removed).
- Offline test: 129 of 129 RELs pass, with 2,468,116 integer, load/store and branch instructions and 506,175 relocated ones compared at two addresses each.
- All 129 RELs: the library is 262 MB. A full build took 20 minutes on a 16-thread desktop; relinking alone took 7.5 minutes. With it, 100 seconds from boot ran with `--no-fallback` and no miss.
- Found the causes of the exit crash and an exit hang. See above.
- Files touched: see "Uncommitted files changed".

### 2026-12-14, agent: primary (exit fixes)

- Applied the two exit fixes above to the normal runner, after the owner's decision.
- Tested by closing the game window, and by the automation stop command, with the window focused and minimised, in three setups: normal, native overlays with `--no-fallback`, and the exact RecompLauncher start arguments in fullscreen. 42 of 42 runs of the new build exited with 0. The old build crashed in 6 of 7 focused runs of the same test.
- Hang: with title updates every 1 ms, the old code hung in 1 of 2 runs and the fixed code in 0 of 8. The FPS title still updates.
- Not tested: Linux, macOS, backends other than Vulkan, and netplay.
- Files touched: `dolphin_runtime.cpp`, `patches/moderngekko-perf.patch`, this file.

### 2026-12-14, agent: primary (16:9, miss rule, play checklist)

- 16:9 runs as recompiled patches, see above. Full library: 271 MB. Offline test: 164 of 164 files pass (129 overlays, 5 patched overlays, 11 parts of `main.dol`, 19 inserts), 0 mismatches, 853 of 853 deliberate damages caught.
- 100 seconds from boot with `--no-fallback`, in 16:9 and in 4:3: no miss. Screenshots every 6 seconds up to the main menu match the Gecko version.
- A lockstep run in 16:9 reported only the known loop and FPSCR differences, at the same `main.dol` addresses as before plus a few in overlay loops, and none in inserted code.
- An independent review found four problems in the choice between the two 16:9 versions. All are fixed: partial libraries, libraries of another version, the player's own codes, and more than one code in the INI.
- DolRecomp's output without `--rel-relocatable` is still byte-identical for `main.dol` and `m769Dll.rel`. With it, three RELs were compared and are identical too.
- Soft reset (B+X+Start) loads the disc's apploader to `0x81200000`, which isn't recompiled. It is a certain miss with `--no-fallback`, found by reading the code.
- Files touched: see "Uncommitted files changed".

### 2026-12-14, agent: primary (direct start, automatic runs, floating-point test)

- Added the direct start and the batch script, see above. The owner asked for preset starting points.
- Full automatic run: 120 of 120 entries native, no miss.
- The full-library floating-point test first reported six differences in m724, m775 and w04. They were a fault in the test: it stopped trying branch outcomes too early. Fixed in `Runner.outcome`; the library was right.
- `play_native.py --start-at` no longer creates `work/native-test/user`, so a later `--from-user` still copies the save.
- Not tested: pressing buttons on a real controller after a direct start, and the full list in 16:9.
- Files touched: `tools/mp7_start_at.*`, `tools/mp7_run.cpp`, `CMakeLists.txt`, `tools/play_native.py`, `tools/run_coverage_batch.py`, `tests/test_overlays_fpu.py`, `docs/play-checklist.md`, this file.

### 2026-12-14, agent: primary (Phase 1 leftovers, start of Phase 2, paused)

- The owner asked to go on with the next phases, then to pause because of other builds on the PC.
- Added host hooks to the recompiled code, native restart, disc reads and settings memory, the automatic use of the overlay library, exit codes 3 to 5, and the fixes for the four floating-point defects. Helpers wrote the memory card, controllers, microphone and setup parts.
- `build_overlays.py` now keeps the time of generated files that didn't change, so a new hook address no longer recompiles everything.
- Zig 0.14.0 for Windows is in `build/zig-download`, with the owner's approval. Its checksum matches the official list.
- One overlay build failed at the link because running games held the DLL.
- State and next steps: see "How to resume".
- Files touched: see "Uncommitted files changed".

### 2026-12-15, agent: primary

- Linked the new overlay library with the owner's OK: 8 minutes. `test_overlays_fpu.py --strict` 0 mismatches, `test_overlays.py` 164 of 164. Rebuilt the runner without the pad test logging.
- Full Easy Setup with Zig passed (setup helper): main module 52 MB, overlays 282 MB, about 1 hour with 8 workers beside a 6-game batch; resume after an interrupted run works; the installed copy loads the library by itself and runs natively with disc reads replaced. Packaging into a scratch folder: 102 MB archive, 80 MB of it Zig.
- Downloaded the zlib (v1.3.1) and zstd (v1.5.6) LICENSE files into `licenses/zig/`; `package_release.py` adds them to the archive.
- `run_coverage_batch.py`: a command file the game had already taken no longer stops the script and leaves the game running.
- Owner decisions: no hybrid build in the end, faster compile with the same quality (plan section "Compile time").
- Batch with `--native-io disc,pad,time` on the new library (6 games at once, beside the setup build): 111 of 118 native at first. The 7 others had stalled or hit a script race under load; alone, all 7 finished natively. 4 minigames sat on the pause screen: headless games take keyboard input from other windows. `run_coverage_batch.py` now binds every pad to a missing device; with that, all 4 finished natively, as in the emulated-I/O batch. `meschk` hits the time limit with and without native I/O. Results: `work/native-test/batch-disc-main`, `batch-disc-rerun`, `batch-disc-rerun2`. w01 and w02 ran in an earlier part (`batch-disc-part1`), both native.

- Compile time: LLVM's GVN memory-dependence search took about two thirds of setup's compile time. Setup now passes `-mllvm -enable-gvn-memdep=false` (stamps changed, so existing installs rebuild once). Measured with two fresh installs, equal load: overlays 9,370 → 5,014 s CPU (1,219 → 665 s wall, 8 workers), main module 1,611 → 1,100 s CPU, libraries 7% smaller. Both overlay tests pass, `--strict` included; unthrottled speed equal on w01 and boot to menu, about 6% more fields on m701. Notes: `zig cc` maps -O1/-O2/-O3 all to clang -O2, and caches objects in its global cache, so timings need a fresh `ZIG_GLOBAL_CACHE_DIR`. 512-instruction chunks didn't help. `MP7_EXTRA_CFLAGS` adds flags for experiments (also to the stamps).

### 2026-12-14, agent: helper (fallback removal, Stage A)

- Design: `docs/phase3/frontend-and-fallback.md`. Stage A done, with no change for players by default.
- Runner: copies all of stdout and stderr, the core's lines included, to `{user}/Logs/runner.log`; on exit 4 it also writes `Logs/native-miss-<time>.txt` with the address. `config.ini` key `netplay_native_overlays=true` (default off) lets netplay use the overlay library, but only in a build whose netplay check compares the library's stamp (`MODERNGEKKO_NETPLAY_EXTRA_FINGERPRINT_ENV`, not in `netplay_compatibility.*` yet); until then it prints a note and nothing changes.
- Setup: `MP7_STRICT_SETUP=1` writes `setup.ok` only when everything is native, exits 6 (no compiler), 7 (compile failed), 8 (no space or folder not writable), refuses `--skip-*`, and logs to `Logs/setup.log`. Without it setup is unchanged.
- `recomplauncher.json`: exit codes 5 and 10-16, and code 4 points to the miss file. Checked against the downloaded schema. `play_native.py` names the miss file on exit 4.
- Tests: `tests/test_runner_and_setup_errors.py` (13 tests, 22 s; the game test only with `MP7_GAME_TESTS=1`). Rebuilt `mp7-runner` and `mp7-prepare` only. Short headless runs: miss run exit 4 with report, m701 start-at run exit 0 with identical console and log output.
- Files touched: `tools/mp7_run.cpp`, `tools/mp7_prepare.cpp`, `recomplauncher.json`, `tools/play_native.py`, `tests/test_runner_and_setup_errors.py` (new), `docs/phase3/frontend-and-fallback.md` (new).

### 2026-12-14, agent: graphics (Phase 3 video, G0 to G2)

- Design: `docs/phase3/graphics.md` (status in section 3.1). New folder `tools/gp7video/`: library `gp7video` builds the unchanged VideoCommon, Null, Vulkan, D3D12 and D3D11 sources with a shim include folder first; the host interface is `include/gp7video/video_host.hpp`, the calls into video `include/gp7video/video_core.hpp`. Own GPFifo port, CP/PE/PI FIFO registers through Dolphin's `MMIO::Mapping`.
- `gp7video_tests` (byte streams, no game data, no window): 48 checks pass on Null, Vulkan, D3D12 and D3D11 (`--backend NAME`), single core. The link map check (runs after every link) finds no Dolphin Core library or Core-only symbol.
- Builds only through the shared build script, at most 8 jobs (Ninja pool `gp7video_jobs`). The current runner's targets are unchanged; the top-level `CMakeLists.txt` was not edited.
- Not done: dual-core test, pictures (G4 FIFO captures skipped by the owner), connection to the native host (G5).
- Files touched: `tools/gp7video/` (new), `docs/phase3/graphics.md`, this file.

### 2026-12-14, agent: helper (Phase 3 audio, steps 1-5)

- Design and status: `docs/phase3/audio.md` (section 3.1). New folder `tools/gp7audio/` with its own `CMakeLists.txt` (Ninja pool of 8): `gp7audio_core` (AX mixer, accelerator, boot ROM loader and mailbox lifted from the emulator's DSP HLE, licence headers kept; no emulator headers), `gp7audio_runner` (object library linked into `mp7-runner`), `gp7audio_tests`, `compare_audio.py`.
- Opt-in parts through `mp7::host::RegisterPart`, not in `all`: `--native-io audio` replaces AIInitDMA/AIStartDMA/AIStopDMA/AIGetDMAStartAddr, ARStartDMA/ARGetDMAStatus and the four DSP mailbox functions, with SDL3 output (nothing with `--audio Null`); `--native-io audio-shadow` replaces nothing and compares a native mixer with the emulator's on every command list. `GP7AUDIO_DUMP=<file>` dumps finished AI buffers in both modes.
- Verified: `gp7audio_tests` pass. m701 start-at, 40 game seconds, headless: shadow 0 of 66.8 million bytes different over 9,944 lists; native mode ran natively to the time limit; native vs emulator dumps identical for 9,634 buffers, then diverge like two emulator runs do (9,631). Dumps deleted.
- Not done: step 6 (native AIInit/ARInit/DSPInit, the two new hook points; needs a module rebuild), step 7 (`__CARDUnlock` guard, file owned by the HLE helper), a full batch with `audio`, listening with a real device.

### 2026-12-14, agent: helper (netplay with the overlay library, Rev 1 only)

- Netplay can use the overlay library: `netplay_native_overlays=true` in `config.ini` (default off, written only when on). The library's stamp goes into the netplay fingerprint through `MODERNGEKKO_NETPLAY_EXTRA_FINGERPRINT` (`netplay_compatibility.*`), also for `--native-overlays`. Both sides print `netplay: compatibility fingerprint <sha1>`; a desync is now printed to stderr. `--start-at` works with `--netplay-host`/`--netplay-join` as a test aid (`NetplayOptions::on_runtime_created`).
- Loopback on 127.0.0.1:26260, two headless instances, `MP7_NETPLAY_AUTO_START=1`, `--start-at m701 --start-players 0`: key off, both reached m701 in lockstep, same fingerprint, same `jit_blocks=1081365`, no desync, exit 0. Key on: same fingerprint (a different one), `jit_blocks=0` on both, m701 linked natively, exit 0. Host on, join off: join refused with exit 12.
- `runner.log` is opened unshared; a second game on the same user folder writes `runner-<pid>.log`.
- Setup rejects Rev 0 always (`wrong-input game Expected USA Mario Party 7 (GP7E01) Rev 1, found Rev 0`, exit 1), also for an installed Rev 0 copy re-run after an update. README and the manifest's input help say Rev 1 only. `setup.py` (developer setup) still accepts Rev 0.
- Tests: `tests/test_runner_and_setup_errors.py`, 17 tests. Patches regenerated (`moderngekko-perf.patch`). Rebuilt `mp7-runner` and `mp7-prepare`.
- Files touched: `tools/mp7_run.cpp`, `tools/mp7_prepare.cpp`, `tools/mp7_netplay.cpp`, `lib/ModernGekko/tools/netplay_compatibility.*`, `frontend_config.*`, `netplay_session.hpp`, `patches/moderngekko-perf.patch`, `recomplauncher.json`, `README.md`, the test file.

### 2026-12-15, agent: helper (guest OS review, no interpreter in recompiled code)

- Wrote `docs/phase3/guest-os.md`: thread and process switching on the recompiled path, which interrupts the game still needs with native I/O, and the time-base risks (random seeds from `OSGetTime`/`OSGetTick`, a board loop limited by time, 500 ms busy-waits).
- DolRecomp's C backend no longer sends `mfspr`/`mtspr` of environment registers (DEC, SPRG, HID0, BATs, WPAR, DMA, PMC, ...) or `dcbst`/`dcbf`/`dcbi`/`icbi` to the interpreter fallback. It calls the runtime's `ppc_mfspr`/`ppc_mtspr`/`ppc_cache_control`, which reach the chassis hooks directly. Each one still ends its block, charges the interpreter's cost after the access (1/2/5/4) and returns to the dispatcher, so exceptions arrive at the same points. Only the 3,120 unused AltiVec words in the RELs still use the fallback.
- Chassis: the hooks for generated code (`HookGuestSPRRead/Write`) pass the pending cycles to Dolphin first and reload the time base afterwards, like `ExecuteSprMove`, so DEC and time-base accesses are timed exactly. **This needs a runner rebuild.** Until then the old runner works but times those accesses without the cycles of the current dispatch.
- Built into the scratchpad, not over the shared copies: standalone `dolrecomp` (DolRecomp's 19 tests pass), the overlay library (`test_overlays.py` 164 of 164, `test_overlays_fpu.py --strict` 0 mismatches) and the main module (0 fallback calls in its C, previously 304).
- Short run with `--native-io all`, m701 and w01, 90 s each, old runner: both native, `fallback=0 hook_fb=0 jit_blocks=0 hook_interp=0`. Before: `hook_fb` 29 and 139 million.
- Files touched: see "Uncommitted files changed"; patches regenerated.

### 2026-12-15, agent: helper (Phase 3 host seam and native host skeleton)

- Design: `docs/phase3/host-and-timing.md`. Step 1 done: the handlers take `mp7::host::Host&` (`tools/mp7_host.hpp`) instead of `Core::System`; the registry moved there from `StaticRecompHle`, which now only forwards the hook. The runner's `DolphinHost` is in `tools/mp7_hle.cpp`. Parts outside `tools/` register with `mp7::host::RegisterPart(name, add)` and are turned on by name in `--native-io`. Disc timing copied to `tools/mp7_dvd_math.hpp`. `MP7_DISC_TRACE=<file>` logs every disc read (both hosts).
- Verified step 1: `run_coverage_batch.py --jobs 2 --native-io all` for m701, w01, inst: all native (m701 finished 117 s, w01 and inst time limit), disc counts as before (m701 329 of 330). Patches regenerated (`apply 0 differ []`).
- Native host `tools/gp7runtime/` (target `gp7-native`, `build/mg/MP7NativeHost.exe`, headless): loads the module and overlay library, boots main.dol from `work/game/sys` (BS2 values; the loader's placement of the file table and bi2 is assumed), one guest clock with an event queue, PI cause/mask, decrementer, VI fields with DI0-3 interrupts, null video (pipe to the FIFO in RAM, PE finish and tokens), stand-ins for DI, SI, EXI, AI (the emulator's sample counter), DSP control/AI DMA/ARAM DMA and the first two DSP mails. `--deterministic` (fixed clock, same counts on every run), watchdog that prints the PC samples when no VI interrupt is handled for 2 guest seconds.
- Boot result: 30 guest s in about 10 s real, 59.8 fields/s, the same 9 disc reads as the emulator host (same lengths and addresses; offsets differ because the runner rebuilds the file table), then waits in `salInitDsp` (`0x800F1740`) for the DSP mixer: that needs the audio part (`gp7audio::AudioHost`).
- Not done: audio and video hooked into the native host (`src/video_gp7.cpp` adapts gp7video behind `GP7RUNTIME_WITH_GP7VIDEO`, not built yet), card part (needs the card classes), input, window, pacing beyond `--pace`.


### 2026-12-15, agent: primary (new game code swapped in, native host to the main menu)

- Swapped in the interpreter helper's verified set: module `build/mod/GP7E01/…-ef984a0833c98449` (now the newest, so the runner and scripts pick it), the overlay library with `build/overlays/generated` and `patched`, and `build/mg/dolrecomp.exe`. The old library, generated, patched and dolrecomp are in `build/swap-backup-2026-12-15`; the old module folder `…-734575dde8adf5d9` is still in `build/mod`. Runner rebuilt.
- 120-entry batch with `--native-io all`, 6 jobs: `work/native-test/batch-all` (running). 12 entries (w10, m701, m704-m706, m708-m713) printed nothing for 2 minutes while builds and native-host tests ran beside them; re-run them alone.
- Native host, `tools/gp7runtime`:
  - Audio part: `src/audio_gp7.cpp` implements `gp7audio::AudioHost` on the machine (clock, events, DSP-interface bits and ARAM from `devices.cpp`, SDL3 output with `--audio sdl`, none by default). Turned on with `--native-io …,audio`. `audio_hle.cpp` and `audio_out.cpp` are compiled into `gp7-native`.
  - Fix in `src/video_null.cpp`: the PE control status bits are write-only (reads give only the enables), as in the emulator. Before, the token handler's read-modify-write cleared a pending finish, so `GXDrawDone` (`0x800B83A0`) waited forever.
  - `--replay <script>`: the pad lines and `end` of `tests/replay` scripts drive port 1-4 by VI field. `GP7_THREADS=1` prints the thread list at the end; `GP7_VIDEO_LOG` / `GP7_DSP_LOG` print PE and DSP-control traffic.
  - Card part: `mp7_hle_card.cpp` and the card file classes (`GCMemcard`, `GCMemcardIO`, `GCMemcardHacks`, `GCIFile`, `GCMemcardUtils`) are built in; slot A is `<user-dir>/GC/USA/Card A/`, no card without `--user-dir`.
  - Result: `MP7NativeHost --native-io all,audio --user-dir <new folder> --replay tests/replay/boot_to_menu.txt --deterministic` goes through title, file select (creates the save `01-GP7E-MARIPA7.gci`) to the main menu (`mdsel7dll`), the same overlays as the runner, 258 disc reads (the runner 258; the first 124 identical in order; the rest differ only in order of streamed-sound reads and 4 sound-bank chunks). 75 guest s in 43 s real, headless.
- Next: gp7video in the native host (`GP7RUNTIME_WITH_GP7VIDEO`), window and live input, pacing; then the 120 entries on the native host (needs `--start-at` there).

### 2026-12-15, agent: primary (native host draws: gp7video connected)

- `GP7RUNTIME_WITH_GP7VIDEO=ON` is now set in `build/mg` (one reconfigure); `MP7NativeHost --video <Null|Vulkan|D3D12|D3D>` draws through `tools/gp7video`, headless. `--shots <folder>` saves the script's `shot <name>` lines as PNGs. The screenshot is taken at the next presented frame, so a shot's field must come before the script's `end` (`boot_to_menu.txt` has its last shot at its `end`; `hostwork/boot_to_menu_shots.txt` in the scratchpad ends 30 fields later).
- VI scan-out in `src/devices.cpp` (`Vi::OutputField`) now does what the emulator's `OutputField` does with its default force-progressive setting: width/stride from the picture configuration (0x48), lines from the vertical timing, top/bottom buffer by field, both fields as one 640x480 picture with stride 1280. Before, it passed a fixed 640/640/480 and a virtual address; the renderer's stride assert (`TextureCacheBase.cpp` 3196) opened a dialog on the owner's screen, and pictures were a single colour.
- Alerts: `MP7NativeHost` registers its own alert handler; every assert or panic goes to stderr as `[alert] …` and the run exits with code 9. Nothing opens a window.
- `GP7VIDEO_STATS=1` prints draw counts every 300 fields (`tools/gp7video/src/video_core.cpp`); `GP7_VI_LOG=1` the VI writes and the first fields.
- Result: boot_to_menu on Vulkan, deterministic, no alerts; the main-menu shot matches the runner's (`work/native-test/native-video/shots/main_menu.png` against `work/native-test/dolphin-trace/replay-out/main_menu.png`; 1x internal resolution here, so smaller).

### 2026-12-15, agent: primary (start-at and batch on the native host)

- `--start-at` logic moved into `tools/mp7_start_at_core.cpp/.hpp` (no emulator headers; guest RAM plus a button callback). The runner's `mp7_start_at.cpp` is now a thin adapter (added `mp7_start_at_core.cpp` to `mp7-runner` in the top-level `CMakeLists.txt`); **the runner hasn't been rebuilt with it yet**.
- Native host: `--start-at <overlay> [--start-players N]` (exit code 5 when not reached), `--automation-dir <folder>` (status.txt with present_count every 30 fields; commands `stop` and `screenshot` + `path=`). Default `--native-io` is now `all,audio` (without the audio part the game waits in `salInitDsp`).
- `tools/run_coverage_batch.py --host native [--video Vulkan]` runs the entries on `MP7NativeHost`; native = exit code 0, no `[alert]`, no "no native code". First try: m720 finished natively (30 game s in 41 s real with Vulkan).
- 120-entry run with `--native-io all` on the runner (new module and library): 108 of 120 in `work/native-test/batch-all`; the 11 that printed nothing (w10, m701, m704-m706, m708-m713) re-run in `work/native-test/batch-all-rerun`; m753 finished but didn't close within 30 s (no counters), re-run it too.
- Owner decision (2026-12-15 06:08 UTC): keep the 15-game-minute limit for boards in all batches.

### 2026-12-15, agent: primary (stop for the usage limit)

- Runner, `--native-io all`: 120 of 120 native. New host: boots to the main menu with sound, card and pictures; 120-entry pass `work/native-test/host-all` left running (it writes `summary.csv` itself). Window, input, pacing and `--gpu-thread` written, not built. Next steps: "How to continue" above.
