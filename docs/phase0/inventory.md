# Phase 0 inventory

Date: 2026-12-14. Disc: GP7E01 revision 1. This is the summary. Details are in [`rel-inventory.md`](rel-inventory.md), [`rel-inventory.csv`](rel-inventory.csv) and [`hardware-access.md`](hardware-access.md).

**How sure this is.** Almost all of it is static analysis. Items marked † were also re-counted by a separate script. Only the run-time section comes from running the game, and only as far as the main menu.

## Code to cover

| | `main.dol` | 129 RELs |
|---|---:|---:|
| Instructions | about 586,000 | 2,925,500 |
| Functions | 8,952 | 37,149 |
| Placeholder names | 3,754 | 36,141 |
| `bctr` † | 97 | 320 |
| `bctrl` † | 249 | 1,705 |
| `blrl` † | 414 | 0 |
| Jump tables | 96 | 156 |
| Instructions sent to the interpreter hook | 304 | 0 apart from the dead code below |

- **REL list with sizes:** `rel-inventory.csv`, one row per file.
- **Unresolved jump tables:** none. All 417 `bctr` sites are explained: 252 tables and 165 C++ member-pointer thunks.
- **Indirect calls:** targets of `bctrl` and `blrl` weren't resolved. Keep a lookup table of function starts.
- **3,000 "unknown" REL words** †: AltiVec instructions in two compiler helpers that nothing refers to. Harmless.
- **Symbols:** function ranges cover every REL completely. One DOL range is wrong: `BranchComChoiceGet` (`0x8021DBB4`) is 8 bytes short †.

## SDK functions to replace

Game code reaches about 298 hardware-facing library functions, 106 of them from RELs. This is a lower bound, because inlined code and callbacks don't show up as calls.

| GX | OS | MusyX | CARD | VI | DVD | AI | PAD | AR | SI |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 113 | 68 | 51 | 18 | 13 | 11 | 8 | 7 | 7 | 2 |

RELs call only GX, OS and VI functions. The microphone library adds 12 more. Names are in section 5 of `rel-inventory.md`.

## What replacing the SDK has to handle

Replacing the SDK function by function is enough, because game code touches no hardware register except the graphics pipe. The extra cases:

1. **Direct pipe writes** from 139 game functions (43 in the DOL, 96 in 47 RELs).
2. **Pipe writes redirected to RAM** between `GXBeginDisplayList` and `GXEndDisplayList`.
3. **Panic and disc-error screens** that the CPU draws straight into the frame buffer.
4. **OS values in low memory** that game code reads directly.
5. **Threads created by 32 minigame RELs** †, used as coroutines.
6. **Two working threads at idle priority**: background loading and movie decoding.
7. **A second DSP user**: memory card unlock.

**Not needed:** EFB reads, bounding box reads and disc audio streaming aren't used. No CPU readback of `GXCopyTex` was found, but that is inferred from cache calls.

## Run-time results so far

From one 100-second boot to the main menu with `--coverage-report`:

- `fallback=0`, yet the JIT was entered 790,373 times. Overlays produced 1,472 of the distinct entry points: `bootmp7Dll` 490, `fileseldll` 607, `mdsel7dll` 375.
- Outside the overlays, the JIT ran only exception vectors in low memory and one `main.dol` function entered by physical address at startup (`0x800A2E74`).
- Never more than one overlay was linked.
- The interpreter hook ran about 15 million times, mostly for cache operations.

## Not done

- **Coverage of boards, minigames, 8-player mode, mic games and saving.** Playing with `--coverage-report <name>.csv` switched on collects this.
- **The regression corpus**, skipped by the owner, who will test against the old hybrid build.
- **The `bootDll` proof of concept, the symbol converter and the GXRuntime trial**, moved to later phases.
