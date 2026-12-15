# Portable Zero-Dependency Static Recompilation Design

**Date:** 2026-12-13
**Goal:** Ensure every RecompLauncher user runs Mario Party 7 (`GP7E01`) as a true native static recomp (`gGP7E01_recomp.{dll,so,dylib}`) without requiring Clang, CMake, Ninja, Python, or Visual Studio to be pre-installed.

## Approaches Considered
1. **Auto-download portable Zig 0.14.0 (`zig cc`) during Easy Setup (fallback only since 2026-12-14):** Keeps the GitHub Release archive small (~20 MB), caches Zig once under `{data}/Cache/zig/`, requires no external build tools, and falls back to full-speed JIT64 if offline.
2. **Bundle Zig directly in every GitHub Release archive (chosen since 2026-12-14):** Works offline during setup, but adds ~50–60 MB to every platform release archive.

## Architecture
1. `MP7RecompPrepare` lifts `sys/main.dol` into 1024-instruction C chunks (`DOLRECOMP_C_CHUNK_INSTRUCTIONS`, down from the 4096 default because LLVM -O2 time grows superlinearly with function size) (`{data}/Cache/recomp.building/gen/`) using the bundled `dolrecomp` binary.
2. `GenerateModuleTables()` in `tools/mp7_prepare.cpp` generates `module_tables.inc` directly in C++ (porting `gen_module_tables.py` with FNV-1a 64-bit DOL chunk hashing), eliminating Python as a runtime dependency.
3. `EnsurePortableZig()` uses the bundled compiler in `zig/` next to the program, then `{data}/Cache/zig/`, then `PATH`. As a last resort it downloads the official Zig 0.14.0 archive with `curl`, checks its SHA-256 and extracts it with `tar` into `{data}/Cache/zig/`.
4. `BuildMainModule()` compiles `module_export.c`, the 6 `GXRuntime/src/core/*.c` files, and all generated `chunks/*.c` in parallel across CPU cores using `zig cc -std=c11 -O2 -g0 -ffp-contract=off -fno-fast-math -fvisibility=hidden`, then links `{data}/StaticRecompModules/gGP7E01_recomp.{dll,so,dylib}` using a response file (`@objects.rsp`).
5. `tools/package_release.py` includes `.exports` files under `recomp-sdk/` so Linux builds can pass `module.exports` as the linker version script.
6. `BuildOverlays()` then does the same for the 129 overlays: `tools/mp7_overlays.cpp` writes the C code (the same as `tools/build_overlays.py --all`), with the 16:9 patches from `recomp-sdk/overlay_patches.txt`. The result is `{data}/StaticRecompModules/gGP7E01_overlays.{dll,so,dylib}`. Each library has a `.version` stamp with the ABI versions, a hash of the recompiler and runtime sources, and the hashes of the game files. Both are built in `{data}/Cache/recomp.building/` and moved into place once linked.
7. `{data}/setup.ok` is written last. If there is no compiler, setup still succeeds and `MP7RecompRunner` runs on Dolphin's full-speed JIT64/JITARM64 core.
