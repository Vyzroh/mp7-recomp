# Phase 3/4: front end, launcher features and removing the emulation fallback

Status: design only, 2026-12-14. Nothing here is built. Companion docs in this folder cover audio, the host core and timing, and graphics; this file does not repeat them and only says which of their pieces each feature needs.

Markers: **[C: file:line]** = checked in that file. **[A]** = assumed, not checked. Line numbers are from the working tree on 2026-12-14.

Goal, from the owner decision of 2026-12-15 (plan, top; HANDOFF, Decisions): the finished product has no hybrid build and no JIT or interpreter fallback. A failed native compile is a setup error with its own exit code and its cause in `{data}/Logs`.

## 1. Features offered today, what they use, what they need without Dolphin

"Host" below means the Dolphin-free GP7Runtime of Phase 3.

| Feature | Today [where] | Dolphin pieces used | Needs in the native host | Effort |
|---|---|---|---|---|
| Window, fullscreen, title, FPS in title | `config.fullscreen`, `show_fps_in_title` from `config.ini` [C: mp7_run.cpp:858-859]; Win32/X11/Wayland/Cocoa platform [C: dolphin_runtime.cpp:620-636]; title set by the main loop (exit-hang fix, HANDOFF) | `UICommon`, Dolphin `Platform*`, `Config::MAIN_FULLSCREEN` | An SDL3 window owned by the host; same keys. Keep the exit fixes: destroy the window before config teardown, set the title on the main thread | Low |
| `--x11`, `--wayland`, `--headless` | [C: mp7_run.cpp:718-731] | Dolphin platforms, headless platform | SDL3 video driver hint; headless = no window, null renderer output, still able to take screenshots off-screen | Low |
| Graphics: resolution, backend, vsync, shader mode, aspect, AA, anisotropy, scaling filter, `--reset-graphics` | `[Video]` keys parsed in frontend_config.cpp:141-195, saved at :321-351; mapped in mp7_run.cpp:826-857 and `ApplyGraphicsOptions`; reset at :394 | VideoCommon config | Same keys and values (plan section 5). Owned by the graphics design; the front end only passes `ConfigResult` on | Graphics doc |
| 16:9 | Recompiled patch set in the overlay library, or the Gecko code on the JIT [C: mp7_run.cpp:956-973] | Dolphin cheat engine for the Gecko path | Library patch set only. Off in netplay today [C: :960-964] | Low (front end) |
| Controllers, auto-binding, hot-plug | SDL3 scan `DetectConnectedSdlGamepads` [C: mp7_run.cpp:429]; writes Dolphin `GCPadNew.ini` profiles [C: :457-650]; rebinding on device change [C: :1077-1097]; prepare writes defaults (`EnsureDefaultControllerConfig`, mp7_prepare.cpp:1586) | `InputCommon` ControllerInterface, GCPad, SI devices. `mp7_hle_pad.cpp` still reads through ControllerInterface and GCPad [C: mp7_hle_pad.cpp:12-20] | Host input layer on SDL3 gamepads: 4 ports, a binding file of our own (read the old `GCPadNew.ini` once to migrate), hot-plug, rumble. The native PAD handler then reads this layer directly | Medium |
| Keyboard | `DInput/0/Keyboard Mouse` on port 1 when no pad, Windows only [C: mp7_run.cpp:78, :459, :553-559] | DInput backend of InputCommon | SDL3 keyboard on every OS, same default keys | Low |
| Microphone (Slot B) | `--mic`/`--no-mic` [C: mp7_run.cpp:724-727]; writes `SlotB = 4` into `Dolphin.ini` [C: :191-215]; native handler `mp7_hle_mic.cpp` uses Cubeb [C: :10] | EXI mic device, Cubeb, GCPad (push-to-talk button) | SDL3 or Cubeb capture owned by the audio layer; push-to-talk read from the host input layer. Same flags | Audio doc + low |
| Audio on/off | `--mute`, `--audio <backend>` [C: mp7_run.cpp:712, :722] | AudioCommon | Audio doc | Audio doc |
| Netplay: lobby, `--netplay-menu`, `--netplay-host`, `--netplay-join`, `--netplay-port`, `--nickname`, `--buffer`, `--controller` | [C: mp7_run.cpp:738-762, :980-1023]; lobby and session in mp7_netplay.cpp and netplay_session.cpp; exit codes 10-16 [C: netplay_session.hpp:16-26] | Dolphin `NetPlayClient`/`NetPlayServer` [C: mp7_netplay.cpp:13-14], pad sync, GCI save sync, fixed-delay mode [C: :699-713], compatibility fingerprint [C: netplay_compatibility.cpp:120-150] | Own lockstep protocol: per-field input exchange with a delay buffer, handshake over a hash of the inputs (game files, generator version, patch set, mod set, not the built `-march=native` module), GCI save transfer before start, guest RAM hash every N fields for desync detection. Needs a deterministic host (host-core doc) | **Hard** |
| Savestates: `--load-state`, in-game states, launcher list, `StateSaves` | [C: mp7_run.cpp:703-709]; automation save/load [C: dolphin_runtime.cpp:334-339]; launcher lists `{data}/StateSaves` [C: moderngekko_launcher.cpp:621-629]; `saves` in manifest | Dolphin `State::SaveAs/LoadAs`, every device's `DoState` | Snapshot of MEM1, ARAM, `CPUState`, scheduler, timers, pending disc/card I/O, mixer voices and renderer state, with a version header. Old Dolphin states can't load; say so in the launcher. Only possible while no guest code runs on host stacks (dispatcher model) | **Hard** |
| Achievements | `rl_ach_init("gc", ReadGameCubeRam)` [C: mp7_run.cpp:1029-1034]; reader uses `Core::System` memory [C: :90-107]; 16 ms poll thread [C: :1105-1112]; casual on savestate and start-at | `Core::System`, `Memory` | Reader over the host MEM1 buffer; `rl_ach_frame()` from the VI retrace instead of a timer thread | Low |
| Mods (`--mods`, `--no-mods`, `{exe}/Mods`, `{data}/Mods`) | [C: mp7_run.cpp:714-717, :860-863]; `ModManager` [C: dolphin_runtime.cpp:604-613] | ModernGekko mod ABI; a mod `host_call` sends its chunk to the JIT (HANDOFF, open question 3) | Mod ABI on the native function table (plan section 5). Until ported, a mod needing a hook the host can't do natively is rejected at load with a message, never run on a JIT | Medium |
| Shader cache, "Clear Shader Cache" | Runner creates `{data}/Cache/Shaders` [C: mp7_run.cpp:812]; manifest `folders.cache` and `clear_cache` action | VideoCommon shader cache | Same folder; renderer's pipeline cache (graphics doc) | Graphics doc |
| Automation dir | `--automation-dir` [C: mp7_run.cpp:728]; commands Pad, PadFrames, ClearPad, Pause, Resume, SaveState, LoadState, Screenshot, ReadMemory, WriteMemory, Stop [C: dolphin_runtime.cpp:290-356]; `run_coverage_batch.py` uses screenshot and stop [C: :102, :128, :136] | `g_frame_dumper`, `State`, InputOverrider, Memory | Re-implement the same file protocol (`automation_protocol.cpp` is host-independent [A]) on the host: pad override, screenshot from the renderer's last frame, memory access, stop. Every automated test in section 3 depends on it, so it comes first | Medium |
| Screenshots | Automation command only [C: dolphin_runtime.cpp:224-238]; a hotkey [A: Dolphin hotkeys, not checked] | `FrameDumper` | Renderer read-back to PNG under `{data}/ScreenShots` | Low |
| `--start-at`, `--start-players` | `mp7_start_at.cpp` [C: includes Memmap, InputOverrider, VideoEvents, :3-9] | Memory, InputOverrider, VI event hook | Host per-field callback, guest memory access, pad override. No other change | Low |
| `--replay`, `--replay-out` | `mp7_replay.cpp` [C: includes CoreTiming, DSP, EXI IPL, FrameDumper, :3-18] | CoreTiming, DSP, EXI clock, FrameDumper | Same as start-at plus a fixed host clock for the card header. Optional tool, port last | Low |
| `--coverage-report` | [C: mp7_run.cpp:775, :915-923] | StaticRecompCoverage | In the host there is nothing to cover: replace with the fatal miss log (section 2) | Drop |
| `--native-io <parts>`, `native_io=` | [C: mp7_run.cpp:769-774, :1050-1061]; off in netplay because that path returns before `Install` [C: :980-1023] | Dolphin devices when off | Always on, no option. Accept and ignore the flag and key | Drop |
| `--cache-affinity` | [C: mp7_run.cpp:1133-1204] | none | Keep as is | None |
| Exit codes | 0 ok; 1 start/runtime failure; 2 bad args or game; 3 native code missing; 4 non-native code reached; 5 start-at/replay not reached [C: mp7_run.cpp:79-82, :1127-1130]; netplay 10-16 | — | Same numbers. Manifest lacks 5 and 10-16 [C: recomplauncher.json `exit_codes`] | Low |
| Setup: extraction, wrong input, progress, update re-run, cancel | [C: mp7_prepare.cpp:1663-1861]; `wrong-input` at :87; stamps `*.version` | DiscIO for `.iso/.rvz` extraction (`DiscIO::CreateVolume`, :1787) | DiscIO stays a setup-only dependency (it is not emulation) [A: acceptable to the owner]; otherwise unchanged | None |

## 2. Removing the emulation fallback

### 2.1 Every place that falls back today

Runner and runtime:

1. `--allow-interpreter` sets `config.allow_interpreter` [C: mp7_run.cpp:732-733]. The launcher always passes it [C: recomplauncher.json `start.args`]; `play.py` passes it when no module is found [C: play.py:60-63, :80-83].
2. No module found: the runner sets `allow_interpreter` and `MODERNGEKKO_STATICRECOMP=0`, so the whole game runs on Dolphin's JIT64/JITARM64 [C: mp7_run.cpp:924-941; core choice in dolphin_runtime.cpp:99-111].
3. **A rejected module is silently dropped when `allow_interpreter` is set** [C: dolphin_runtime.cpp:585-596]. With the launcher's start args, an ABI-mismatched module after an update plays the whole game on the JIT with no message to the player.
4. Netplay: no overlay library [C: mp7_run.cpp:892-893], so all overlays run on the fallback JIT; no module means plain JIT64 [C: mp7_netplay.cpp:700-704]. 16:9 is forced off [C: mp7_run.cpp:960-964].
5. `native_overlays=false` in `config.ini` and the launcher's advanced setting "Recompiled Boards and Minigames: Off" [C: frontend_config.cpp:209; recomplauncher.json `native_overlays`].
6. Gecko 16:9 or any player code in `GP7E01.ini` (`HasOtherCheats`) keeps the Gecko path, whose code writes force the JIT [C: mp7_run.cpp:318, :969-973].
7. Overlay chunk fails its hash or relocation check (changed code) → JIT (HANDOFF, "How it works"; `VerifyChunk` [C: StaticRecompOverlays.h:114]).
8. Core: `StaticRecompCore` builds a real Jit64/JitArm64 at init [C: StaticRecompCore.cpp:247-258]; runs the whole game on it when the module's game ID doesn't match [C: StaticRecompCore_Run.cpp:121-124]; sends each miss to it [C: :270-275]; uses the interpreter when there is no JIT [C: :276-285].
9. Forced-fallback addresses run on the interpreter **before** the `--no-fallback` check, so one instruction still runs emulated [C: StaticRecompCore_Run.cpp:260-265; HANDOFF]. `STATICRECOMP_NATIVE_SPR=1` covers the known `mfspr/mtspr` set and is only on with `--no-fallback` (HANDOFF).
10. Lockstep (`STATICRECOMP_LOCKSTEP=1`) compares against the interpreter [C: StaticRecompLockstep*.cpp]. Developer only.
11. Rev 0: no overlay library is possible (`mp7_overlays.cpp:464, :474, :903` reject it [C]), so its overlays always run on the JIT. The manifest input help promises Rev 0 works [C: recomplauncher.json `inputs[0].help`].

Setup:

12. Zig missing or download failed → "the game will run on the JIT" [C: mp7_prepare.cpp:869, :1411-1416].
13. Any main-module failure returns false and setup still exits 0 [C: :1339-1416, :1595-1625].
14. Any overlay failure is caught, logged "The overlays will run on the JIT", setup exits 0 [C: :1558-1563].
15. `setup.ok` is written with `overlays=jit` **before** the overlay stage so a cancelled setup is playable [C: :1604-1608], and is rewritten with `main=jit` when nothing compiled [C: :1567-1572, :1617].
16. `--skip-recomp` and `--skip-overlays` give a JIT game [C: :1690-1693, :1656].
17. Developer setup: `setup.py` warns and continues when the overlays fail [C: setup.py:405-416], `--no-overlays` [C: :470]; the test `test_failed_overlays_are_only_a_warning` locks that in [C: tests/test_prepare_overlays.py:209-220].
18. Text that promises the fallback: README lines 22, 106, 137, 166 [C]; manifest help for `aspect_ratio` and `native_overlays` [C]; `package_release.py` has no fallback logic [C: grep].

### 2.2 Final behaviour

**Setup (`MP7RecompPrepare`).** It either produces a playable native game or fails. Exit codes (new ones marked):

| Code | Meaning | stdout | Log |
|---|---|---|---|
| 0 | Main module and overlay library current, `setup.ok` written | `progress 1.000 Setup complete` / `Already set up` | — |
| 1 | Wrong input (`wrong-input game …` line, contract rule 5), or extraction/IO failure | `wrong-input …` or nothing extra | `Logs/setup.log` |
| 2 | Bad arguments | usage | — |
| 6 (new) | No usable C compiler: bundled Zig missing or damaged and the download failed | — | `Logs/setup.log`: what was tried |
| 7 (new) | Recompiling or linking failed (main module or overlays), or the new library failed `CheckOverlayLibrary` | — | `Logs/static_recomp_build.log` or `overlay_build.log`, plus one summary line in `Logs/setup.log` |
| 8 (new) | Not enough disk space or the data folder isn't writable | — | `Logs/setup.log` |

- Rev 0 becomes a wrong-input rejection ("This is Rev 0; only USA Rev 1 is supported for now") until Rev 0 has its own tables. **Needs the owner's OK**, because it removes a working path for Rev 0 players.
- `setup.ok` is written last, only when both libraries are current; its content stays `main=native overlays=native` so old parsers still read it. A cancel or failure leaves no `setup.ok`, so the launcher runs setup again ([C: guide rule 3]; resume of a cancelled build already works, HANDOFF 2026-12-15).
- `prepare.done` can't list per-platform library names (plan section 6), so `setup.ok` stays the one file the launcher checks.
- The integration guide's rule 6 says to "gracefully fall back" without a compiler [C: RecompLauncher-Integration-Guide.md:168]. The owner decision overrides it; bundling Zig keeps setup offline-capable. Note this in the submission.
- Whether RecompLauncher shows a per-code message for `prepare` exit codes is not known [A]; the manifest's `exit_codes` is documented for `start` only. Setup therefore also prints one plain line to stderr per failure, and keeps stdout to `progress` lines.

**Runner.** It never starts emulated code.

- Before creating the window: the main module and the overlay library must both exist, load, and match the stamps; otherwise exit 3 with "The native game code is missing or out of date. Run setup again." and the reason in `Logs/runner.log`.
- A miss at run time (unknown branch target, failed chunk check, forced-fallback address) is always fatal: exit 4, and a file `Logs/native-miss-<date>.txt` with the address, overlay and offset, last native code and LR (the text `DescribeMiss` already builds [C: StaticRecompCore.cpp:170-182]). Today the miss text goes only to stderr [C: no log file written in mp7_run.cpp except the coverage report], although the manifest tells the player to look in the Logs folder.
- Player Gecko/AR codes: data-only writes may run; a code that writes guest code is refused with a message naming the code, until the prepare-time patch compiler covers it.
- `--allow-interpreter`, `--native-io`, `--native-overlays`, `--no-fallback`, `native_overlays=`, `native_io=` stay accepted and are ignored (plan rule 5).

**Developer-only.** Behind a CMake option `MP7_DEV_FALLBACK` (off in `release.yml`), until the Dolphin core leaves the link: `--allow-jit` (the old default), `STATICRECOMP_LOCKSTEP`, `MODERNGEKKO_STATICRECOMP=0`, `--coverage-report`, setup's `--skip-recomp/--skip-overlays`. After Phase 3 none of them exist; the offline tests (`test_overlays.py`, `test_overlays_fpu.py`) keep their own reference models.

### 2.3 Changes, file by file, in an order that keeps the game playable

**Stage A: now, inside the Dolphin host, no loss for any player.**

1. `tools/mp7_run.cpp`: write `Logs/runner.log` (stderr copy) and the `native-miss-*.txt` file; add the "rejected module" message (log only, behaviour unchanged).
2. `recomplauncher.json`: add exit codes 5 and 10-16 to `exit_codes` (text from `netplay_session.hpp`).
3. Netplay with the overlay library: in `mp7_run.cpp:892` stop excluding netplay; add the overlay library's stamp and the patch-set hash to `CompatibilityFingerprint` (`netplay_compatibility.cpp:120`), replacing the built-module fingerprint by an input hash, because `-march=native` modules differ between PCs (plan section 5). Allow 16:9 in netplay when both sides use the library patch set. Test: two local instances (section 3, T7).
4. `mp7_prepare.cpp`: introduce exit codes 6-8 and `Logs/setup.log` behind an environment switch `MP7_STRICT_SETUP=1`, default off. Lets CI run the strict path before players see it.
5. `tests/`: add the static and setup tests of section 3 that don't depend on the flip.

**Stage B: when Phase 2 is signed off (still the Dolphin host). This is the actual removal.**

6. `mp7_prepare.cpp`: strict by default. `BuildMainModule`/`BuildOverlays` failures return the new codes; delete the early `WriteSetupStamp(…, false)` at :1608; write `setup.ok` once at the end; Rev 0 → `wrong-input` (owner's OK); remove "runs on the JIT" texts (:869, :1414, :1560, :1614, :1656).
7. `mp7_run.cpp`: remove the no-module JIT branch (:924-941) → exit 3; library required (:892-908) → exit 3; `RequireNative` always on (:910-914); ignore the old flags; forced-fallback list must be empty and `STATICRECOMP_NATIVE_SPR` on by default (`StaticRecompCore_Run.cpp:260`, `StaticRecompCore_SMC.cpp:242`).
8. `dolphin_runtime.cpp:585-596`: a rejected module is always an error (`ModuleRejected`), whatever `allow_interpreter` says.
9. `StaticRecompCore.cpp:247-258` and `_Run.cpp:121-124, :270-285`: create the fallback JIT only in `MP7_DEV_FALLBACK` builds; a game-ID mismatch is a start error. Regenerate `patches/dolphin-perf.patch` and `patches/moderngekko-perf.patch`.
10. `mp7_netplay.cpp:700-704`: no JIT64 core; refuse without a module (exit 2 → `InvalidConfiguration`).
11. `recomplauncher.json`: drop `--allow-interpreter` from `start.args`; remove the `native_overlays` setting (keep `Core/native_overlays` out of `ensure`/`new`, or leave it harmlessly); rewrite the Rev 0 input help and the `aspect_ratio` help; exit code 4 text points to `native-miss-*.txt`.
12. `play.py`: no `--allow-interpreter`; a missing module prints "run setup first" and exits.
13. `setup.py:405-416, :470`: overlay failure is an error; `--no-overlays` only with a "developer build, not playable without `--allow-jit`" note. Flip `test_failed_overlays_are_only_a_warning`.
14. `README.md`: remove the JIT promises (lines 22, 106, 137, 166); state Rev 1 only.
15. `package_release.py`: audit that the manifest has no `--allow-interpreter` and that the staged runner was built without `MP7_DEV_FALLBACK` (a `--version` line from the runner listing build options [A: needs adding]).

**Stage C: with the host replacement (Phase 3/4).**

16. The new host links no Dolphin `Core/PowerPC`; there is no JIT to fall back to. `MP7_DEV_FALLBACK` and its flags disappear.
17. Port the features of section 1 in this order: automation (tests depend on it) → window/input/keyboard → achievements → start-at → mic (with audio) → savestates → mods → netplay → replay.
18. Each stage keeps the old runner in the archive until the new one passes section 3, then the old one is removed.

## 3. Test plan that needs no person

All runs use the automation directory, computer players (`--start-players 0`), a scratch `--user-dir`, hidden windows, and the existing batch script. Nothing touches the owner's save or the hybrid reference build.

| # | Test | Pass criterion |
|---|---|---|
| T1 | Static: manifest schema (`package_release.py validate_manifest`), no `--allow-interpreter` in `start.args`, every runner exit code has an `exit_codes` entry, no "JIT" in player-facing help text | All true |
| T2 | Static: no `std::make_unique<Jit64>` / `JitArm64` reachable in a release configuration (grep plus a link-map check that `Jit64::` symbols are absent from the release runner) | No symbols |
| T3 | Setup unit tests (`tests/test_prepare_overlays.py` style, mocked compiler): compiler missing → 6; compile fails → 7; library check fails → 7; disk full → 8; cancel mid-overlays → no `setup.ok`; re-run → resumes; wrong input and Rev 0 → `wrong-input` and 1 | Codes, log files and stdout as in 2.2 |
| T4 | Setup end-to-end on CI with the real bundled Zig (long job, nightly only): fresh `prepare`, update re-run prints `Already set up` and exits 0 | Contract checklist items pass |
| T5 | Runner refusals: no module, no library, stale stamp, rejected ABI → exit 3 and `Logs/runner.log`; each old flag accepted | Exit 3, game never starts |
| T6 | Batch: all 120 entries with the strict runner, 4:3 and 16:9 | 120 of 120 exit 0, `jit_blocks=0` in each log, no `native-miss` file |
| T7 | Netplay loopback: host and join on 127.0.0.1 from two instances, scripted inputs on both, one minigame and 5 board minutes; guest RAM hash compared every 600 fields; also one forced mismatch (different patch set) | Equal hashes; the mismatch is refused at handshake with exit 12 |
| T8 | Savestates: save at field N, keep going to N+600 and hash RAM; load the state, run to N+600 again | Same hash and same screenshot |
| T9 | Achievements: `RL_ACH_TEST` / `RL_ACH_TEST_LOG` (guide line 194) | Test log shows memory reads and a clean close |
| T10 | Mic: `MP7_MIC_TEST_WAV` with "Yes"/"Fire" in Dart Attack via start-at | Game reacts as with the emulated path |
| T11 | Controllers without hardware: SDL virtual joystick attach/detach during a run | Binding file updated, port 1 follows, no crash |
| T12 | Exit: close by automation stop and by window close, 20 runs each | 40 of 40 exit 0 |
| T13 | Injected miss: patch one overlay word in RAM through automation `WriteMemory` | Exit 4 and a `native-miss` file naming that overlay and offset |
| T14 | Clean repo and archive audit (`verify_clean_repo.py`, `package_release.py` audit) | No game data |

## 4. Risks

- **Netplay.** Today it gets determinism from Dolphin's lockstep and the JIT on both sides. Moving it to the overlay library (Stage A3) and then to an own protocol (Stage C) are the two biggest behaviour changes; T7 is the only automatic guard. Owner play over the internet is still needed before release.
- **Savestates** depend on all host state being serialisable. Any host thread that owns guest-visible state (audio mixer, disc reads) must be quiesced at a field boundary. Old states won't load.
- **Silent JIT today** (2.1 item 3): an update that changes the module ABI already makes players run the whole game emulated without knowing. Stage A1 makes it visible; Stage B8 makes it an error.
- **Rev 0 players** lose the game at Stage B unless Rev 0 tables exist. Owner decision needed.
- **Setup time** is now mandatory for everyone (about an hour on a shared 16-thread PC, more on a laptop; plan "Compile time"). A compiler bug on a player's PC becomes a setup failure instead of a slower game.
- **Player Gecko codes and mods** that write code stop working until the patch compiler and mod ABI port cover them.
- **Launcher handling of `prepare` exit codes** is unknown [A]; the stderr line and `Logs/setup.log` are the fallback for the player.
