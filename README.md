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
5. The 129 overlays (`.rel` files with the boards, minigames and menus) are recompiled the same way into a second library, `gGP7E01_overlays`. This works with USA Rev 1. Setup needs both libraries: there is no just-in-time fallback.
6. **ModernGekko** (RecompCore / Dolphin-derived runtime) loads `gGP7E01_recomp`, runs `main.dol` natively, and provides Vulkan/OpenGL/D3D11 graphics, Cubeb audio, SDL3 GameCube controllers, save states, and netplay.

## Windows Quick Start (Portable Folder)

This section walks a Windows 10/11 player from nothing to a working portable install in a folder of their choice, for example `D:\Games\Roms\PC\Mario Party 7\`. Pick **one** of the three options below. Option A and Option B need no development tools at all.

### Folders at a Glance

| Folder | What it is | Needed to play? | Safe to delete after setup? |
| --- | --- | --- | --- |
| Your disc image (e.g. `E:\Mario Party 7 (USA).iso`) | Your own legally dumped `.iso` / `.rvz`. Setup only **reads** it; it is never modified, moved, or deleted. | Only during setup | Yes, it's your file to keep or not |
| Install folder (e.g. `D:\Games\Roms\PC\Mario Party 7\`) | The unzipped release, or the copied staged `dist\MP7Recomp-native-<date>\` build: `MP7NativeHost.exe`, `MP7RecompPrepare.exe`, `Play.bat`, the Microsoft C++ runtime DLLs, `Sys\`, `recomplauncher.json`. | **Yes** | No |
| User data folder (`user\` inside the install folder in the portable setup below) | Settings (`config.ini`, `Config\`), saves (`GC\`), save states, shader cache (`Cache\`), logs (`Logs\`), the extracted game (`Game\`), and the compiled `gGP7E01_recomp.dll` (`StaticRecompModules\`). | **Yes** | No (this is your saves) |
| Source folder (e.g. `C:\Users\you\mp7-recomp\`) | The cloned Git repository, only used when building from source (Option C). | No | Yes, once your install folder works |
| Build folders inside the source folder (`build\`, `work\`, `dist\`) | CMake output, your extracted game used by the build, and the staged portable build. | No (after you copy the staged `dist\MP7Recomp-native-<date>\` out) | Yes, together with the source folder |

> **Where data goes if you just double-click `MP7Recomp.exe`:** the built-in GUI launcher stores settings, saves, and its extracted copy of the game in `%LOCALAPPDATA%\MP7Recomp\` (type that into the Explorer address bar to open it). To keep **everything** inside your install folder, set up and start the game with `MP7RecompPortable.exe` (or the `Play.bat` it writes) as described below, which passes `--user-dir` so all writable data stays in `user\`.

### Option A: RecompLauncher (Recommended)

1. Install [RecompLauncher](https://recomplauncher.com) and add **Mario Party 7 Recompiled**.
2. Run **Easy Setup** and select your Mario Party 7 (USA) `.iso` / `.rvz` when asked. The launcher verifies the disc, extracts a private copy, and compiles the game natively. Your original image is left untouched.
3. Click **Play**. RecompLauncher handles the install folder, updates, user data, and save backups for you.

### Option B: Portable Release Zip (No Launcher, No Dev Tools)

1. Install the latest [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vc14/vc_redist.x64.exe) if you don't have it.
2. Download `MP7Recomp-v<version>-Windows-x64.zip` from [Releases](https://github.com/Vyzroh/mp7-recomp/releases) and extract it into your chosen folder, for example `D:\Games\Roms\PC\Mario Party 7\`. You should see `MP7RecompPortable.exe`, `MP7NativeHost.exe`, `MP7RecompPrepare.exe`, `dolrecomp.exe`, the C++ runtime DLLs (`vcruntime140*.dll`, `msvcp140*.dll`), `Sys\`, `recomp-sdk\` and `zig\` directly inside that folder (not inside an extra sub-folder).
3. Double-click **`MP7RecompPortable.exe`**. In its window:
   - Next to **disc image**, click **Browse...** and pick your own Mario Party 7 (USA) `.iso` / `.rvz` (you can also drag the file onto the window).
   - **Install folder** is already set to the folder you extracted to. Leave it, or click **Browse...** to pick another folder and the program files are copied there for you.
   - Optionally tick **Create a desktop shortcut**, then click **Set up**.

   The progress bar follows the setup. The first run uses the bundled Zig compiler in `zig\` (or, if it's missing, downloads one into `user\Cache\zig\`) and compiles `user\StaticRecompModules\gGP7E01_recomp.dll`; this can take several minutes. Setup either compiles the whole game or fails with an error code and the reason in `user\Logs\` (`static_recomp_build.log` for the main program, `overlay_build.log` for the boards, minigames and menus); it never finishes with part of the game left uncompiled. If you are offline and the compiler isn't there yet, it fails; run it again once you are online.
4. When it says **Mario Party 7 is ready**, click **Play**. Setup also writes `Play.bat` into the install folder, so next time just double-click `Play.bat` (or the desktop shortcut, or open `MP7RecompPortable.exe` and click **Play**). Every setting, save, and cache lives in `user\`, so you can move or back up the whole folder at once.

`MP7RecompPortable.exe` is not an installer: it writes nothing to the registry, Program Files, or anywhere outside the install folder (apart from the desktop shortcut if you ask for one), and your disc image is only read.

<details>
<summary>Prefer Command Prompt? The same setup by hand</summary>

```bat
cd /d "D:\Games\Roms\PC\Mario Party 7"
MP7RecompPrepare.exe --data "%CD%\user" --game="E:\Mario Party 7 (USA).iso"
```

**Expected result:** a series of `progress ...` lines ending with exit code 0, and the folders `user\Game\sys\` and `user\Game\files\` now exist. Then create `Play.bat` in the same folder with this content:

```bat
@echo off
start "" "%~dp0MP7NativeHost.exe" --game "%~dp0user\Game" --user-dir "%~dp0user" --window %*
```

</details>

**Updating:** extract the new release zip over the install folder. Only the program files are replaced; keep `user\` and `Play.bat`. Then open `MP7RecompPortable.exe` and click **Set up again** with the disc box left empty (or run `MP7RecompPrepare.exe --data "%CD%\user"` from the install folder). It keeps your extracted game and saves, refreshes the compiled module if needed, and ends with `Already set up`.

The finished folder looks like this:

```text
D:\Games\Roms\PC\Mario Party 7\
  MP7RecompPortable.exe      Point-and-click setup and Play button for this folder
  MP7NativeHost.exe          The game itself (Play.bat starts this)
  MP7RecompPrepare.exe       Setup step (MP7RecompPortable runs it): extracts + compiles your disc into user\
  dolrecomp.exe, recomp-sdk\ Open-source recompiler used by MP7RecompPrepare (no game data)
  Sys\                       Runtime data and Mario Party 7 settings (GameSettings\GP7E01.ini)
  vcruntime140*.dll, msvcp140*.dll   Microsoft C++ runtime, next to the programs
  recomplauncher.json, LICENSE
  Play.bat                   Your portable shortcut (written by MP7RecompPortable)
  user\                      ALL writable data: Game\, GC\ saves, Config\, Cache\, Logs\, StaticRecompModules\
```

### Option C: Build From Source, Then Move the Build to Another Drive

1. Install the [Windows build prerequisites](#building-from-source--windows), then build as described in [Quick Start](#quick-start):
   ```bat
   cd /d C:\Users\you
   git clone --recurse-submodules https://github.com/Vyzroh/mp7-recomp.git
   cd mp7-recomp
   python setup.py --disc "E:\Mario Party 7 (USA).iso"
   ```
   **Expected result:** the script ends with `Mario Party 7 Recompiled is ready!`. The playable build is a **new** folder `dist\MP7Recomp-native-<date>\` inside the source folder (a second run the same day makes `…-2`), and nothing else in the source folder is needed to play. Setup never merges into or overwrites an existing folder. `--no-stage` builds without staging. To replace an existing install, run `python setup.py --skip-extract --stage-to dist\MP7Recomp --replace`: it asks `[y/N]` (add `--yes` without a terminal), first copies the old programs, libraries and `Sys\` to `dist\MP7Recomp.bak-<date>\`, and never touches `user\` (saves and settings). Each staged folder has a `staged-by.txt` with the commit and module hash.
2. Copy the playable build to its final location. This `robocopy` command prints only errors and a short summary instead of every file:
   ```bat
   robocopy "C:\Users\you\mp7-recomp\dist\MP7Recomp-native-<date>" "D:\Games\Roms\PC\Mario Party 7" /E /NFL /NDL /NP /NJH
   ```
   `robocopy` uses unusual exit codes: **0 to 7 mean success** (for example `1` means "files were copied"), and **8 or higher means something failed**. In the summary table, `FAILED` should be `0`. Run `echo %ERRORLEVEL%` right after the copy to check.
3. Nothing else needs copying: `setup.py` places your extracted game in `<staged folder>\user\Game\` (hard-linked from `work\game\`, so it takes no extra disk space) and writes the **relative** path `user/Game` into `default-game.txt`, so the copied build keeps working after the source folder is deleted.
4. Double-click `MP7RecompPortable.exe` in the new folder and click **Play**, or create the same `Play.bat` as in Option B and double-click it. The compiled `gGP7E01_recomp.dll` from your build is already in the install folder and is picked up automatically.

### First Launch and Selecting Your Game

- With `Play.bat` (Options B and C), the game is already configured and boots straight into Mario Party 7.
- If you open `MP7Recomp.exe` and it shows no game, click **Browse for ISO / WBFS / RVZ** and pick your own disc image. The launcher extracts a private copy into `%LOCALAPPDATA%\MP7Recomp\games\Game\` and remembers it in `default-game.txt` next to the exe. Your image on `E:` (or wherever it lives) is only read, never copied over, moved, or deleted.

### Cleaning Up After a Source Build

Once your install folder launches correctly from its new location:

1. **Close everything using the source folder first:** any Command Prompt / PowerShell window whose current directory is inside it (run `cd /d C:\` in that window), File Explorer windows showing it, editors, and the game itself. Windows refuses to delete a folder that a program is still "inside", which is why deletion can fail until you `cd` out.
2. Delete the source folder, for example from `C:\`:
   ```bat
   cd /d C:\
   rmdir /s /q "C:\Users\you\mp7-recomp"
   ```
   This removes everything the project generated: the clone, `build\`, `work\` (your extracted copy, not your original image), and `dist\`. Nothing else on your system was created by this project.
3. **Shared development tools are not project files.** Git, Python, Visual Studio 2022 Build Tools, CMake, Ninja, LLVM/Clang, and Scoop were installed by you and may be used by other programs. Keep them if you develop or build other software. If you installed them only for this project, uninstall them normally via **Settings → Apps** (or `scoop uninstall cmake ninja llvm` for Scoop installs) rather than deleting their folders by hand. The game does **not** need any of them to run.
4. Do **not** delete your install folder's `user\` directory unless you want to lose your saves and settings. To remove the GUI launcher's own data as well, delete `%LOCALAPPDATA%\MP7Recomp\`.

## Prerequisites

### Playing via RecompLauncher (Recommended)
- **Windows:** Only the latest [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vc14/vc_redist.x64.exe) is required (usually already installed). No Clang, CMake, Ninja, Python, or Visual Studio is needed — Easy Setup handles everything automatically, without an internet connection.
- **Linux:** Needs `curl`, `tar`, and standard runtime libraries (`libcurl`, `libusb-1.0`, `libpulse`, `libasound2`, `libudev`, `libevdev`, `libxrandr`, `libxi`, `libxkbcommon`, `libvulkan1`).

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
   This builds the runtime and recompiler, extracts your disc locally into `work/game/`, recompiles `main.dol` into `gGP7E01_recomp.dll` and the overlays into `gGP7E01_overlays.dll`, and stages a self-contained portable folder in a new `dist/MP7Recomp-native-<date>/` (never over an existing one; see Option C for `--no-stage` and `--replace`). The overlays take about 20 minutes on a fast PC; `--no-overlays` skips them.

3. Play:
   ```bash
   python play.py           # Opens the MP7Recomp GUI launcher (settings, controllers, Netplay, Play)
   python play.py --direct  # Boots directly into local play (1–4 controllers / 8-Player Mode)
   ```

### Building manually with CMake

`setup.py` applies two required source patches to the submodules before building. If you run CMake yourself, apply them first or the build fails with errors about missing `vsync` / `shader_mode` members:

```bash
git submodule update --init --recursive
git -C lib/ModernGekko apply --ignore-whitespace ../../patches/moderngekko-perf.patch
git -C lib/ModernGekko/vendor/dolphin apply --ignore-whitespace ../../../../patches/dolphin-perf.patch
```

On macOS, also pass `-DCMAKE_CXX_FLAGS=-fexperimental-library` when configuring.

## Multiplayer (Local 1–4P / 8P & Online Netplay)

### Local Multiplayer (2–4 Players & 8-Player Mode)
All 4 GameCube controller ports (`SIDevice0..3`) are enabled automatically, and up to 4 connected SDL3 gamepads (Xbox, PlayStation, Switch Pro, generic USB/Bluetooth) are auto-bound to Ports 1–4 on launch (with a Windows keyboard fallback on Port 1 if no gamepad is connected). Mario Party 7's **8-Player Mode** (2 players sharing each controller across 4 ports) works out of the box.

### Online Multiplayer (Direct-IP Netplay)
Play with up to 4 PCs (or mixed local + online, up to 4 GameCube ports / 8 players sharing controllers) over TCP lockstep Netplay with automatic save sync and adaptive input buffering:

- **Via GUI Launcher:** Run `python play.py` (or `MP7Recomp.exe`) → click **Host Netplay** or **Join Netplay**.
- **Via CLI:**
  ```bash
  # Host a party on TCP port 2626 (forward TCP 2626 or use LAN / Tailscale / ZeroTier)
  python play.py --host --port 2626 --name Mario

  # Join a friend's party
  python play.py --join <host-ip> --port 2626 --name Luigi
  ```
- Inside the **Mario Party 7 — Online Netplay Lobby**, each player can select 1–4 local controllers (gamepads or keyboard), chat, ready up, and see live **GameCube Port 1–4** assignments before the host clicks **Start Party**.
- All players must use the same Mario Party 7 disc revision (`GP7E01` USA Rev 1).

## GameCube Microphone & Recomp Achievements

- **GameCube Microphone (Slot B):** Enabled by default using your system's default recording microphone (Windows / macOS / Linux via Cubeb) for Mario Party 7's Mic Minigames. Hold **Back / Select** or **L1** on a controller (or **M** on keyboard) to talk. Toggle it off anytime via `--no-mic` or in RecompLauncher under **Audio → GameCube Microphone (Slot B)**.
- **Recomp Achievements:** Integrates the [RecompAchievements](https://github.com/elripalda/RecompAchievements) SDK (`gc` memory reader, 60 Hz frame polling) for RecompLauncher achievements, Beaten/Mastered tracking, and leaderboards. Automatically acts as a no-op outside RecompLauncher.
- **RecompLauncher Native Recomp (Zero External Dev Tools):** Release archives bundle `dolrecomp`, the open-source `recomp-sdk/` sources and the C compiler **Zig 0.14.0** (zero game data). During Easy Setup, `MP7RecompPrepare` recompiles the game for your CPU, first the main program and then the boards, minigames and menus. Expect about an hour on a fast PC and several hours on a slow one, and keep 2 GB free for temporary files. Setup writes its finished marks (`setup.ok` and `StaticRecompModules/module.ok`) only when both libraries are built, so cancelling after the main program leaves no playable game: run setup again and it continues, reusing what is already built. If something can't be compiled, setup fails with an error code and the reason in the `Logs` folder; there is no JIT fallback. The **Recompiled Boards and Minigames** setting has no effect.

## Controllers & Settings

- Launch **`python play.py`** (or `dist/MP7Recomp/MP7Recomp.exe`) to open the built-in GUI launcher (or configure in **RecompLauncher**), where you can:
  - Select your graphics backend (**Vulkan** for NVIDIA/Linux, **Direct3D 12** recommended for AMD Radeon on Windows 11, **Direct3D 11**, **OpenGL**, or **Metal** on macOS), internal resolution (default `1280x720` 2x for smooth handheld/iGPU performance; 1x–6x selectable), **Shader Compilation** (**Hybrid UberShaders** or **Async Skip Drawing** for handhelds/iGPUs), and **VSync**
  - In RecompLauncher (or `config.ini`), also pick the **Aspect Ratio** (original 4:3 or true 16:9 widescreen), **Anti-Aliasing**, **Anisotropic Filtering** and output scaling filter (see [Graphics Settings](#graphics-settings))
  - Toggle fullscreen and FPS counter
  - Configure GameCube controller bindings (supports Xbox, PlayStation, Switch, and generic SDL3 controllers via `Config/GCPadNew.ini`)
  - Manage save states and netplay
- Game saves are stored in Dolphin folder-memory-card format under `GC/` inside your user data folder: `user/GC/` when started via `Play.bat` or `python play.py --direct`, `%LOCALAPPDATA%\MP7Recomp\GC\` when started from `MP7Recomp.exe`, or `{data}/GC/` under RecompLauncher. See [Folders at a Glance](#folders-at-a-glance).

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

**Widescreen notes (experimental).** The 16:9 patch is the community code from Dolphin's game settings database. The library with the recompiled overlays contains a recompiled version of it. Avoid combining it with SSAA. During Online Netplay it is turned off (4:3 is used) so that both players' game memory stays identical.

## Troubleshooting

- **`Visual Studio 2022 ... was not found`**: Install Visual Studio 2022 (or Visual Studio Build Tools) with the **Desktop development with C++** workload and Windows 10/11 SDK.
- **Slow frame rate on MSVC**: Install LLVM/Clang (`scoop install llvm`) and re-run `python setup.py --skip-extract --toolchain clang`. Clang `-O3` + ThinLTO is significantly faster than MSVC for the generated C chunks.
- **Extracting `.rvz` files**: `setup.py` supports `.rvz` directly (either via `pip install zstandard`, or automatically via `MP7Recomp.exe --extract`).
- **Build fails with errors about missing `vsync` or `shader_mode` members**: The ModernGekko/Dolphin patches in `patches/` were not applied. Re-run `python setup.py`, which applies them automatically, or apply them by hand as shown in [Building manually with CMake](#building-manually-with-cmake).
- **`Failed to apply patch ...`**: The submodules are at a different commit or have local edits. Run `git submodule foreach --recursive git checkout -- .` and `git submodule update --init --recursive`, then re-run `setup.py`.
- **The app opens without the game configured after moving or deleting the source folder**: `default-game.txt` still points at the old `work\game` path. Copy the extracted game and update `default-game.txt` as shown in [Option C](#option-c-build-from-source-then-move-the-build-to-another-drive), step 3, or click **Browse for ISO / WBFS / RVZ** and select your disc again.
- **`robocopy` printed a long log; did it work?**: Check the `FAILED` column of the summary (it should be `0`) and `echo %ERRORLEVEL%` (0 to 7 is success). Add `/NFL /NDL /NP /NJH` to hide the per-file listing.
- **`The process cannot access the file because it is being used by another process` when deleting a folder**: A terminal, Explorer window, or the game is still using it. Close them, or run `cd /d C:\` in the terminal, then delete again.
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
patches/                         Required ModernGekko & Dolphin source patches (applied by setup.py)
setup.py                         End-to-end build, extract, recompile, and stage script
play.py                          Launcher helper for dist/MP7Recomp/
```

## Credits & License

- **[DolRecomp](https://github.com/ExpansionPak/DolRecomp)** — PowerPC Gekko static recompiler (GPL-3.0)
- **[ModernGekko](https://github.com/ExpansionPak/ModernGekko)** & **[RecompCore](https://github.com/ExpansionPak/RecompCore)** — Native GameCube runtime (GPL-3.0 / Dolphin GPL-2.0+)
- **[GameCube Static Recomp Guide](https://github.com/Spaced1127/GameCube-Static-Recomp-Guide)** — Reference methodology for `StaticRecompIdlePC`, Clang module compilation, and clean distribution

This repository is licensed under the **GNU General Public License v3.0** (`LICENSE`), matching ModernGekko and DolRecomp.
