<p align="center">
  <img src="assets/logo.png" alt="Mario Party 7 Recompiled" width="540">
</p>

<p align="center">
  <a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
</p>

# Mario Party 7 Recompiled (`GP7E01`)

A static recompilation project that builds a native PC port of **Mario Party 7 (USA / `GP7E01`)** using [DolRecomp](https://github.com/ExpansionPak/DolRecomp) and [ModernGekko](https://github.com/ExpansionPak/ModernGekko).

> **Legal / No Game Files Notice**
> This repository contains **zero Nintendo game files, disc images, executables, assets, or generated game code**. You must supply your own legally dumped copy of *Mario Party 7* (USA, `GP7E01`, `.iso` or `.rvz`). All extraction and static recompilation happen locally on your machine.

## How It Works

1. `tools/gcdisc.py` extracts your local *Mario Party 7* disc into `work/game/` (`sys/` + `files/`, gitignored).
2. `tools/find_idle_loops.py` locates your disc revision's `OSThread::SelectThread` idle spin loop (`0x800A5248` on USA Rev 1) and configures `StaticRecompIdlePC` in `GP7E01.ini` so waits idle cleanly at 59.94 Hz.
3. **DolRecomp** translates all ~586,000 Gekko PowerPC instructions in `main.dol` into split C chunks (`144` chunks, `0` unknown instructions).
4. **Clang (`-O3` + ThinLTO)** compiles the generated C into a native shared library (`gGP7E01_recomp.dll` / `.so` / `.dylib`).
5. The 129 overlays (`.rel` files with the boards, minigames and menus) are recompiled the same way into a second library, `gGP7E01_overlays`. This works with USA Rev 1. Without this library they run on the slower just-in-time compiler (JIT).
6. **ModernGekko** (RecompCore / Dolphin-derived runtime) loads `gGP7E01_recomp`, runs `main.dol` natively, and provides Vulkan/OpenGL/D3D11 graphics, Cubeb audio, SDL3 GameCube controllers, save states, and netplay.

## Prerequisites

### Playing via RecompLauncher (Recommended)
- **Windows:** Only the [Microsoft Visual C++ 2015–2022 Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe) is required (usually already installed). No Clang, CMake, Ninja, Python, or Visual Studio is needed — Easy Setup handles everything automatically, without an internet connection.
- **Linux:** Needs standard runtime libraries (`libcurl`, `libusb-1.0`, `libpulse`, `libasound2`, `libudev`, `libevdev`, `libxrandr`, `libxi`, `libxkbcommon`, `libvulkan1`).

### Building from Source — Windows
- **[Git for Windows](https://git-scm.com/download/win)**
- **[Python 3.10+](https://www.python.org/downloads/windows/)**
- **[Visual Studio 2022 Build Tools](https://visualstudio.microsoft.com/downloads/#build-tools-for-visual-studio-2022)** (or Visual Studio 2022) with the **Desktop development with C++** workload (MSVC x64 + Windows SDK)
- **CMake**, **Ninja**, and **LLVM/Clang** (recommended for full 60 FPS module compilation)
  - Quick install via [Scoop](https://scoop.sh):
    ```powershell
    scoop install cmake ninja llvm
    ```
  - Or download directly: [CMake](https://cmake.org/download/) · [Ninja](https://github.com/ninja-build/ninja/releases) · [LLVM/Clang](https://releases.llvm.org/)
- Your own dumped **Mario Party 7 (USA)** `.iso` or `.rvz`
  - Optional for `.rvz` direct extraction via `tools/gcdisc.py`: `pip install zstandard` (otherwise `setup.py` automatically falls back to ModernGekko's built-in extractor).

### Building from Source — Linux (Ubuntu / Debian)
```bash
sudo apt-get update && sudo apt-get install -y \
  git python3 curl tar build-essential cmake ninja-build pkg-config \
  libasound2-dev libpulse-dev libudev-dev libevdev-dev \
  libx11-dev libxext-dev libxrandr-dev libxi-dev libxfixes-dev \
  libxcursor-dev libxinerama-dev libxkbcommon-dev \
  libwayland-dev wayland-protocols libgl1-mesa-dev \
  libvulkan-dev libcurl4-openssl-dev libusb-1.0-0-dev
```

### Building from Source — macOS
```bash
xcode-select --install
brew install cmake ninja pkg-config python
```

## Quick Start

1. Clone this repository with submodules:
   ```bash
   git clone --recurse-submodules https://github.com/Vyzroh/mp7-recomp.git
   cd mp7-recomp
   ```
   *(If you already cloned without `--recurse-submodules`, `setup.py` will initialize them automatically.)*

2. Run the one-command setup with your own Mario Party 7 disc image:
   ```bash
   python setup.py --disc "path/to/Mario Party 7 (USA).iso"
   ```
   This builds the runtime and recompiler, extracts your disc locally into `work/game/`, recompiles `main.dol` into `gGP7E01_recomp.dll` and the overlays into `gGP7E01_overlays.dll`, and stages a self-contained portable folder in `dist/MP7Recomp/`. The overlays take about 20 minutes on a fast PC; `--no-overlays` skips them.

3. Play:
   ```bash
   python play.py           # Opens the MP7Recomp GUI launcher (settings, controllers, Netplay, Play)
   python play.py --direct  # Boots directly into local play (1–4 controllers / 8-Player Mode)
   ```

## Multiplayer (Local 1–4P / 8P & Online Netplay)

### Local Multiplayer (2–4 Players & 8-Player Mode)
All 4 GameCube controller ports (`SIDevice0..3`) are enabled automatically, and up to 4 connected SDL3 gamepads (Xbox, PlayStation, Switch Pro, generic USB/Bluetooth) are auto-bound to Ports 1–4 on launch (with a Windows keyboard fallback on Port 1 if no gamepad is connected). Mario Party 7's **8-Player Mode** (2 players sharing each controller across 4 ports) works out of the box.

### Online Multiplayer (Direct-IP Netplay)
Play with up to 4 PCs (or mixed local + online, up to 4 GameCube ports / 8 players sharing controllers) over UDP lockstep Netplay with automatic save sync and adaptive input buffering:

- **Via GUI Launcher:** Run `python play.py` (or `MP7Recomp.exe`) → click **Host Netplay** or **Join Netplay**.
- **Via CLI:**
  ```bash
  # Host a party on UDP port 2626 (forward UDP 2626 or use LAN / Tailscale / ZeroTier)
  python play.py --host --port 2626 --name Mario

  # Join a friend's party
  python play.py --join <host-ip> --port 2626 --name Luigi
  ```
- Inside the **Mario Party 7 — Online Netplay Lobby**, each player can select 1–4 local controllers (gamepads or keyboard), chat, ready up, and see live **GameCube Port 1–4** assignments before the host clicks **Start Party**.
- All players must use the same Mario Party 7 disc revision (`GP7E01` USA Rev 1).

## GameCube Microphone & Recomp Achievements

- **GameCube Microphone (Slot B):** Enabled by default using your system's default recording microphone (Windows / macOS / Linux via Cubeb) for Mario Party 7's Mic Minigames. Hold **Back / Select** or **L1** on a controller (or **M** on keyboard) to talk. Toggle it off anytime via `--no-mic` or in RecompLauncher under **Audio → GameCube Microphone (Slot B)**.
- **Recomp Achievements:** Integrates the [RecompAchievements](https://github.com/elripalda/RecompAchievements) SDK (`gc` memory reader, 60 Hz frame polling) for RecompLauncher achievements, Beaten/Mastered tracking, and leaderboards. Automatically acts as a no-op outside RecompLauncher.
- **RecompLauncher Native Recomp (Zero External Dev Tools):** Release archives bundle `dolrecomp`, the open-source `recomp-sdk/` sources and the C compiler **Zig 0.14.0** (zero game data). During Easy Setup, `MP7RecompPrepare` recompiles the game for your CPU, first the main program and then the boards, minigames and menus. Expect about an hour on a fast PC and several hours on a slow one, and keep 2 GB free for temporary files. Once the main program is done you can cancel: the game is then playable, and running setup again finishes the rest. If something can't be compiled, setup still finishes and that part runs on Dolphin's JIT64/JITARM64 core; the reason is in the `Logs` folder. To run the boards, minigames and menus on the JIT anyway, turn off **Display → Recompiled Boards and Minigames** (advanced), or set `native_overlays = false` under `[Core]` in `config.ini`.

## Controllers & Settings

- Launch **`python play.py`** (or `dist/MP7Recomp/MP7Recomp.exe`) to open the built-in GUI launcher (or configure in **RecompLauncher**), where you can:
  - Select your graphics backend (**Vulkan** for NVIDIA/Linux, **Direct3D 12** recommended for AMD Radeon on Windows 11, **Direct3D 11**, **OpenGL**, or **Metal** on macOS), internal resolution (default `1280x720` 2x for smooth handheld/iGPU performance; 1x–6x selectable), **Shader Compilation** (**Hybrid UberShaders** or **Async Skip Drawing** for handhelds/iGPUs), and **VSync**
  - In RecompLauncher (or `config.ini`), also pick the **Aspect Ratio** (original 4:3 or true 16:9 widescreen), **Anti-Aliasing**, **Anisotropic Filtering** and output scaling filter (see [Graphics Settings](#graphics-settings))
  - Toggle fullscreen and FPS counter
  - Configure GameCube controller bindings (supports Xbox, PlayStation, Switch, and generic SDL3 controllers via `Config/GCPadNew.ini`)
  - Manage save states and netplay
- Game saves are stored in Dolphin folder-memory-card format under `dist/MP7Recomp/user/GC/`.

## Graphics Settings

All graphics options live in the **Display** group of the game's page in RecompLauncher (Show Advanced Options reveals the scaling filter). Without the launcher, edit the `[Video]` section of `config.ini` in your user folder (`{data}` under RecompLauncher, `dist/MP7Recomp/user/` for source builds). Settings are read on every launch and saved between launches.

| Key | Values | Default | What it does |
| --- | --- | --- | --- |
| `resolution` | `640x528` (1x), `1280x720` (2x), `1920x1080` (3x), `2560x1440` (4x), `3840x2160` (6x), `5120x2880` (8x), `7680x4320` (12x), `auto` | `1280x720` | Internal rendering resolution. `auto` picks the largest multiple of the native resolution that fits the window. The window or fullscreen size is separate. |
| `aspect_ratio` | `auto`, `4:3`, `16:9`, `stretch` | `auto` | `auto`/`4:3` keep the original 4:3 picture. `16:9` (experimental, see below) turns on a game patch that widens the 3D view and moves the HUD to the new screen edges, so nothing is stretched. `stretch` fills the window and distorts the image. |
| `antialiasing` | `none`, `msaa2`, `msaa4`, `msaa8`, `ssaa2`, `ssaa4`, `ssaa8` | `none` | MSAA smooths polygon edges. SSAA also smooths textures and alpha-tested edges and costs more. If your GPU doesn't support the chosen sample count, anti-aliasing turns off. |
| `anisotropic_filtering` | `default`, `1x`, `2x`, `4x`, `8x`, `16x` | `default` | Sharper textures at steep viewing angles. |
| `scaling_filter` | `default`, `bilinear`, `bicubic`, `sharp_bilinear`, `area` | `default` | How the image is scaled to your screen. |
| `vsync` | `true`, `false` | `false` | `true` removes tearing on fixed-refresh monitors. Leave it `false` on VRR (FreeSync / G-Sync) displays for the lowest input lag. |
| `shader_mode` | `hybrid`, `async_skip` | `hybrid` | Shader compilation mode (see above). |
| `fullscreen`, `show_fps_in_title` | `true`, `false` | `true`, `false` | Window mode and FPS counter. |

To restore the default graphics settings, use **Reset to Default** in RecompLauncher, or start the runner once with `--reset-graphics`. That resets resolution, aspect ratio, anti-aliasing, filtering, V-Sync, shader mode and the FPS counter, and keeps your backend, window mode, controllers and netplay settings.

**Frame rate.** Mario Party 7 runs at 60 FPS, and its game logic, animations, cutscenes and input are timed to the 60 Hz video signal. The recomp always runs at that native 60 FPS. Running it faster speeds up the whole game rather than adding frames, and the community 30 Hz code is known to break some minigames, so neither is offered as an option. V-Sync and VRR only change how those 60 frames reach your screen.

**Widescreen notes (experimental).** The 16:9 patch is the community code from Dolphin's game settings database. The library with the recompiled overlays contains a recompiled version of it. Without that library, the patched parts (including the matrix math used for every 3D object) run on the slower JIT: expect frame drops then (around 45 FPS in some menus even on fast PCs), and avoid combining it with SSAA. During Online Netplay it is turned off (4:3 is used) so that both players' game memory stays identical.

## Troubleshooting

- **`Visual Studio 2022 ... was not found`**: Install Visual Studio 2022 (or Visual Studio Build Tools) with the **Desktop development with C++** workload and Windows 10/11 SDK.
- **Slow frame rate on MSVC**: Install LLVM/Clang (`scoop install llvm`) and re-run `python setup.py --skip-extract --toolchain clang`. Clang `-O3` + ThinLTO is significantly faster than MSVC for the generated C chunks.
- **Extracting `.rvz` files**: `setup.py` supports `.rvz` directly (either via `pip install zstandard`, or automatically via `MP7Recomp.exe --extract`).
- **First-run shader hitching**: Vulkan shaders are compiled once and cached in `dist/MP7Recomp/user/Cache/Shaders`. Subsequent launches load from cache.

## RecompLauncher Integration & Releases

This project ships a schema-validated `recomplauncher.json` manifest and a headless native setup helper (`MP7RecompPrepare`) so players can install, configure, and play through [RecompLauncher](https://github.com/elripalda/RecompLauncher) (including Easy Setup, verified USA disc checks, in-launcher video/audio settings, Big Picture mode, save backups, and Mods/Logs shortcuts).

To package a clean, zero-game-data GitHub Release zip with `recomplauncher.json` at the top level:

```bash
python tools/package_release.py --version 0.1.0 --zig path/to/zig-windows-x86_64-0.14.0
```

`--zig` is the unpacked [Zig 0.14.0](https://ziglang.org/download/#release-0.14.0) download for your system. It goes into the archive so that setup works offline. `--no-zig` leaves it out, and players' setup then downloads it.

This creates `dist/MP7Recomp-v0.1.0-Windows-x64.zip`, validates `recomplauncher.json` against the official RecompLauncher JSON schema, verifies that zero copyrighted game files or compiled game modules are included, and prints the archive SHA-256.

## Supported Discs

| Region | Disc ID | Revision | Retail Size | Redump CRC-32 | `main.dol` SHA-256 | `StaticRecompIdlePC` |
| --- | --- | --- | --- | --- | --- | --- |
| USA | `GP7E01` | Rev 1 | `1,459,978,240` | `8582361b` | `57946fbbc2f24907dca8d77690c05150a0eb014e87f0335e51e4d978a2361a74` | `0x800A5248` |

*Only USA Rev 1 is supported for now. Setup rejects USA Rev 0 (`GP7E01`); support for it may come later.*

## Repository Layout

```text
config/GameSettings/GP7E01.ini   Mario Party 7 runtime & GX/EFB settings
config/overlay_patches.txt       Resolved 16:9 patches for setup (made by tools/gecko_patches.py --table)
lib/ModernGekko/                 Submodule: ModernGekko runtime + RecompCore + DolRecomp
tools/gcdisc.py                  GameCube ISO/RVZ inspector and extractor
tools/find_idle_loops.py         Detects OSThread::SelectThread idle PC from main.dol
tools/verify_clean_repo.py       Verifies zero copyrighted game data is tracked in Git
setup.py                         End-to-end build, extract, recompile, and stage script
play.py                          Launcher helper for dist/MP7Recomp/
```

## Credits & License

- **[DolRecomp](https://github.com/ExpansionPak/DolRecomp)** — PowerPC Gekko static recompiler (GPL-3.0)
- **[ModernGekko](https://github.com/ExpansionPak/ModernGekko)** & **[RecompCore](https://github.com/ExpansionPak/RecompCore)** — Native GameCube runtime (GPL-3.0 / Dolphin GPL-2.0+)
- **[GameCube Static Recomp Guide](https://github.com/Spaced1127/GameCube-Static-Recomp-Guide)** — Reference methodology for `StaticRecompIdlePC`, Clang module compilation, and clean distribution

This repository is licensed under the **GNU General Public License v3.0** (`LICENSE`), matching ModernGekko and DolRecomp.
