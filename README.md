<p align="center">
  <img src="assets/logo.png" alt="Mario Party 7 Recompiled" width="540">
</p>

<p align="center">
  <a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
</p>

# Mario Party 7 Recompiled

A static recompilation project that builds a native PC port of **Mario Party 7** (USA `GP7E01`, Europe `GP7P01`, Japan `GP7J01`; see [Supported Discs](#supported-discs)) using [DolRecomp](https://github.com/ExpansionPak/DolRecomp) and [ModernGekko](https://github.com/ExpansionPak/ModernGekko).

> **Legal / No Game Files Notice**
> This repository contains **zero Nintendo game files, disc images, executables, assets, or generated game code**. You must supply your own legally dumped copy of *Mario Party 7* (`.iso` or `.rvz`). All extraction and static recompilation happen locally on your machine.

## How It Works

1. `tools/gcdisc.py` extracts your local *Mario Party 7* disc into `work/game/` (`sys/` + `files/`, gitignored).
2. `tools/find_idle_loops.py` locates your disc revision's `OSThread::SelectThread` idle spin loop (`0x800A5248` on USA Rev 1) and configures `StaticRecompIdlePC` in `GP7E01.ini` so waits idle cleanly. (File names here are those of the USA version; the other versions have `GP7P01` or `GP7J01` in their place.)
3. **DolRecomp** translates all ~586,000 Gekko PowerPC instructions in `main.dol` into split C chunks (`144` chunks, `0` unknown instructions).
4. **Clang (`-O3` + ThinLTO)** compiles the generated C into a native shared library (`gGP7E01_recomp.dll` / `.so` / `.dylib`).
5. The 129 overlays (`.rel` files with the boards, minigames and menus) are recompiled the same way, into one small library each (`gGP7E01_packs`) and an index (`gGP7E01_overlays_index`). Setup makes the index and the menus. Boards and minigames follow while you play, or before the game starts if you prefer; the game waits for one that isn't ready. There is no just-in-time fallback.
6. **MP7NativeHost** (no emulator core) loads these libraries, runs the whole game natively, and provides Vulkan/Direct3D 12/Direct3D 11 graphics (Dolphin's VideoCommon), Cubeb audio, SDL3 GameCube controllers and netplay.

## Windows Quick Start (Portable Folder)

This section walks a Windows 10/11 player from nothing to a working portable install in a folder of their choice, for example `D:\Games\Roms\PC\Mario Party 7\`. Pick **one** of the three options below. Option A and Option B need no development tools at all.

### Folders at a Glance

| Folder | What it is | Needed to play? | Safe to delete after setup? |
| --- | --- | --- | --- |
| Your disc image (e.g. `E:\Mario Party 7 (USA).iso`) | Your own legally dumped `.iso` / `.rvz`. Setup only **reads** it; it is never modified, moved, or deleted. | Only during setup | Yes, it's your file to keep or not |
| Install folder (e.g. `D:\Games\Roms\PC\Mario Party 7\`) | The unzipped release, or the copied staged `dist\MP7Recomp-native-<date>\` build: `MP7NativeHost.exe`, `MP7RecompPrepare.exe`, `Play.bat` (written by setup), the Microsoft C++ runtime DLLs, `Sys\`, `recomplauncher.json`. | **Yes** | No |
| User data folder (`user\` inside the install folder in the portable setup below) | Settings (`config.ini`, `Config\`), shader cache (`Cache\`), logs (`Logs\`), the extracted game (`Game\`), and the compiled `gGP7E01_recomp.dll` (`StaticRecompModules\`). | **Yes** | No |
| Saves folder | Standalone / portable runs: `Documents\My Games\Mario Party 7 Recompiled\GC\` (survives updates and new install folders). Under RecompLauncher: `{data}\GC\`. See [Where are my saves?](#where-are-my-saves). | **Yes** | No (this is your saves) |
| Source folder (e.g. `C:\Users\you\mp7-recomp\`) | The cloned Git repository, only used when building from source (Option C). | No | Yes, once your install folder works |
| Build folders inside the source folder (`build\`, `work\`, `dist\`) | CMake output, your extracted game used by the build, and the staged portable build. | No (after you copy the staged `dist\MP7Recomp-native-<date>\` out) | Yes, together with the source folder |

> **Where data goes:** RecompLauncher stores your settings, saves, and extracted game in its own `{data}` folder. Portable setups (`MP7RecompPortable.exe` / `Play.bat`) keep settings, caches, logs, and the extracted game in `user\`, while game saves live in `Documents\My Games\Mario Party 7 Recompiled\GC\` so extracting a new version into a fresh folder never separates you from your saves (pass `--save-dir <folder>` to override).

### Option A: RecompLauncher (Recommended)

1. Install [RecompLauncher](https://recomplauncher.com) and add **Mario Party 7 Recompiled**.
2. Run **Easy Setup** and select your Mario Party 7 `.iso` / `.rvz` when asked. The launcher verifies the disc, extracts a private copy, and compiles the game natively. Your original image is left untouched.
3. Click **Play**. RecompLauncher handles the install folder, updates, user data, and save backups for you.

### Option B: Portable Release Zip (No Launcher, No Dev Tools)

1. Install the latest [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vc14/vc_redist.x64.exe) if you don't have it.
2. Download `MP7Recomp-v<version>-Windows-x64.zip` from [Releases](https://github.com/Vyzroh/mp7-recomp/releases) and extract it into your chosen folder, for example `D:\Games\Roms\PC\Mario Party 7\`. You should see `MP7RecompPortable.exe`, `MP7NativeHost.exe`, `MP7RecompPrepare.exe`, `dolrecomp.exe`, the Microsoft C++ runtime DLLs the programs need, `Sys\`, `recomp-sdk\` and `zig\` directly inside that folder (not inside an extra sub-folder). `Play.bat` isn't in the zip; setup writes it.
3. Double-click **`MP7RecompPortable.exe`**. In its window:
   - Next to **disc image**, click **Browse...** and pick your own Mario Party 7 `.iso` / `.rvz` (you can also drag the file onto the window).
   - **Install folder** is already set to the folder you extracted to. Leave it, or click **Browse...** to pick another folder and the program files are copied there for you.
   - Optionally tick **Create a desktop shortcut**, then click **Set up**.

   The progress bar follows the setup. The first run uses the bundled Zig compiler in `zig\` (or, if it's missing, downloads one into `user\Cache\zig\`) and compiles the main program and the menus into `user\StaticRecompModules\`; this can take several minutes. Boards and minigames are compiled afterwards (see **Game Compilation** in the settings window). Setup either finishes its part or fails with an error code and the reason in `user\Logs\` (`static_recomp_build.log` for the main program, `overlay_build.log` for the menus, `pack_build.log` for what is compiled later). If you are offline and the compiler isn't there yet, it fails; run it again once you are online.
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
  vcruntime140*.dll, msvcp140*.dll   Microsoft C++ runtime (the DLLs the programs need)
  recomplauncher.json, LICENSE
  Play.bat                   Your portable shortcut (written by setup)
  user\                      Game\, Config\, Cache\, Logs\, StaticRecompModules\ (saves live in Documents\My Games\Mario Party 7 Recompiled\GC\)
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

- With `Play.bat` (Options B and C), the game is already configured and boots straight into Mario Party 7 (`MP7NativeHost.exe --game "%~dp0user\Game" --user-dir "%~dp0user" --window`).
- With RecompLauncher (Option A), run **Easy Setup** and pick your disc image; RecompLauncher starts `MP7NativeHost.exe` with `--game {data}/Game --user-dir {data} --window`. With `MP7RecompPortable.exe` (Options B and C), click **Set up** to extract and compile your disc into `user\Game\`, then click **Play**. Your disc image is only read, never modified, moved, or deleted.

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
4. Do **not** delete your install folder's `user\` directory unless you want to lose your saves and settings.

## Prerequisites

### Playing via RecompLauncher (Recommended)
> Windows is the main platform. The Linux (x64) and macOS (Apple Silicon) versions are built and checked automatically, but they have had little testing on real desktops. Please report problems on GitHub.

- **Windows:** Only the latest [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vc14/vc_redist.x64.exe) is required (usually already installed). No Clang, CMake, Ninja, Python, or Visual Studio is needed — Easy Setup handles everything automatically, without an internet connection.
- **Linux:** Needs `curl`, `tar`, and standard runtime libraries (`libcurl`, `libusb-1.0`, `libpulse`, `libasound2`, `libudev`, `libevdev`, `libxrandr`, `libxi`, `libxkbcommon`, `libwayland-client`, `libwayland-cursor`, `libvulkan1`).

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
- Your own dumped **Mario Party 7** `.iso` or `.rvz`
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
   This builds the runtime and recompiler, extracts your disc locally into `work/game/`, recompiles `main.dol` into `gGP7E01_recomp.dll` and the overlays into `gGP7E01_overlays_index.dll` and `gGP7E01_packs/`, and stages a self-contained portable folder in a new `dist/MP7Recomp-native-<date>/` (never over an existing one; see Option C for `--no-stage` and `--replace`). The overlays take about 20 minutes on a fast PC; `--no-overlays` skips them.

3. Play from the staged `dist/MP7Recomp-native-<date>/` folder: double-click `Play.bat` (or open `MP7RecompPortable.exe` and click **Play**), or run `MP7NativeHost.exe` directly:
   ```bat
   dist\MP7Recomp-native-<date>\MP7NativeHost.exe --game dist\MP7Recomp-native-<date>\user\Game --user-dir dist\MP7Recomp-native-<date>\user --window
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
Up to 4 connected gamepads (Xbox, PlayStation, Switch Pro, generic USB/Bluetooth) take GameCube Ports 1–4 in the order they are found, and the keyboard plays Port 1 while no gamepad is there. If a gamepad disconnects during a game, the other players keep their ports, and it takes the free port again when it comes back. Mario Party 7's **8-Player Mode** (2 players sharing each controller across 4 ports) works out of the box.

### Online Multiplayer (Direct-IP Netplay)
Play with 2 to 4 PCs over TCP lockstep netplay with adaptive input buffering. One PC hosts and the others join it. Each PC brings one or more controllers (the keyboard counts as one when there is no gamepad), up to 4 in total. The microphone and achievements are off during netplay.

- **Via RecompLauncher:** Configure netplay in RecompLauncher (or in `config.ini` under `[Netplay]`) and launch `MP7NativeHost.exe`.
- **Via CLI:**
  ```bat
  # Host a party on TCP port 2626 (forward TCP 2626 or use LAN / Tailscale / ZeroTier)
  MP7NativeHost.exe --game user\Game --user-dir user --window --netplay-host --netplay-port 2626 --netplay-nickname Mario

  # The same with a lobby (chat, ports, Ready), or without one for 3 PCs
  MP7NativeHost.exe --game user\Game --user-dir user --window --netplay-host --netplay-lobby
  MP7NativeHost.exe --game user\Game --user-dir user --window --netplay-host --netplay-players 3

  # Join a friend's party
  MP7NativeHost.exe --game user\Game --user-dir user --window --netplay-join <host-ip> --netplay-port 2626 --netplay-nickname Luigi
  ```
- **From the settings window:** the **Multiplayer** tab (the startup settings window, also `--settings`) takes a nickname, input buffer (Auto, 2, 4, 6 or 8 frames) and port, with a **Host a party** card (shows this PC's LAN / Tailscale IPv4 addresses and a **Copy invite** button) and a **Join a party** card (**Paste invite** or paste the whole invite into the host address box, or type `address` / `address:port`). **Host** and **Join** save `config.ini` and open the **lobby**: it shows the players with their ping and controllers, who plays which port (the host can change it), a chat, and a **Ready** button. The host clicks **Start Party** once everybody is ready. Players can join until then. If a player leaves during the game, it ends for everybody. All players need the same release, game copy and cheat codes, and widescreen is turned off during netplay. For step-by-step Tailscale, port forwarding, and troubleshooting help, see the [Netplay Setup Guide](docs/NETPLAY.md).
- All players must use the same version of the game: USA, Europe and Japan can't play with each other (exit code 12).
- **Saves:** players don't need the same saves. When a player joins, the host's memory card (and console settings) is copied to their PC, and they play the session on that copy in `GC\Netplay\Card A` inside the save folder (replaced at every session; see "Where are my saves?"). A joining player's own saves in `GC\USA\Card A` (or `EUR`, `JAP`) are never read or changed in netplay. The host plays on its own card as usual, so anything saved during a netplay session (unlocks, records) is kept on the host's PC only.
- **Graphics:** each player can use any GPU and backend (Vulkan, Direct3D 12 or Direct3D 11). Graphics output never reaches game memory, so the PCs stay in sync.

## GameCube Microphone & Recomp Achievements

- **GameCube Microphone (Slot B):** Enabled by default using your system's default recording microphone (Windows / macOS / Linux via Cubeb) for Mario Party 7's Mic Minigames. Hold **Back / Select** or **L1** on a controller (or **M** on keyboard) to talk. Toggle it off anytime via `--no-mic` or in RecompLauncher under **Audio → GameCube Microphone (Slot B)**.
- **Recomp Achievements:** Integrates the [RecompAchievements](https://github.com/elripalda/RecompAchievements) SDK (`gc` memory reader, 60 Hz frame polling) for RecompLauncher achievements, Beaten/Mastered tracking, and leaderboards. Automatically acts as a no-op outside RecompLauncher. Achievements work with the USA version only: their conditions are tied to that version's memory, so they stay off with a European or Japanese disc.
- **RecompLauncher Native Recomp (Zero External Dev Tools):** Release archives bundle `dolrecomp`, the open-source `recomp-sdk/` sources and the C compiler **Zig 0.14.0** (zero game data). During Easy Setup, `MP7RecompPrepare` recompiles the main program and menus for your CPU, which takes about 7 minutes on a fast 8-core PC and longer on slower ones; keep 2 GB free for temporary files. The remaining boards and minigames compile in the background while you play (or all at once before starting, if you choose **Compile everything first** in Settings). Finished menus, boards and minigames are kept if you stop early, while the main game code starts over if setup is stopped before it finishes. If something can't be compiled, setup fails with an error code and the reason in the `Logs` folder; there is no JIT fallback. The **Recompiled Boards and Minigames** setting has no effect.

## Controllers & Settings

- Configure settings in **RecompLauncher** (or edit `config.ini` in your user folder before starting `MP7NativeHost.exe`), where you can:
  - Select your graphics backend (**Vulkan** for NVIDIA/Linux, **Direct3D 12** recommended for AMD Radeon on Windows 11, **Direct3D 11**; Macs always use **Metal**; **OpenGL** isn't available in this version yet and starts on Vulkan), internal resolution (default `1280x720` 2x for smooth handheld/iGPU performance; 1x–8x plus Auto selectable), **Shader Compilation** (**Hybrid UberShaders** or **Async Skip Drawing** for handhelds/iGPUs), and **VSync**
  - In RecompLauncher (or `config.ini`), also pick the **Aspect Ratio** (original 4:3, true 16:9 widescreen, or Stretch to Window), **Anti-Aliasing**, **Anisotropic Filtering** and output scaling filter (see [Graphics Settings](#graphics-settings))
  - Toggle fullscreen and FPS counter
  - Set up netplay (the settings window's **Multiplayer** tab hosts or joins a party and opens its lobby)
- **Remapping controls:** the **Controls** tab of the settings window (shown at startup, or with `--settings`) lists every GameCube input (A/B/X/Y, Start, Z, L, R, D-Pad, main stick and C-stick directions, microphone push-to-talk) with a **Keyboard** and a **Gamepad** view, each with a primary and a secondary binding. Click a binding (or press Enter / A on it), then press the new key, button, stick direction or trigger; **Esc** cancels, **Delete** clears, **Reset controls** restores that device's defaults. Gamepad capture also times out after 10 seconds. The layout applies to every connected gamepad (and the keyboard on Port 1), is saved in `config.ini` under `[Controls]` (`kb_a=Z`, `kb_stick_up2=Up`, `pad_a=South`, `pad_l=LeftTrigger`, `stick_deadzone=4000`; a missing or invalid entry keeps the default) and stays on your PC: netplay only exchanges the resulting GameCube pad state, so it is not part of the compatibility check. F1–F8 (save states) and F10, F11 and F12 (overlay, fullscreen, screenshot) can't be rebound. Set `GP7_LOG_PAD=1` to log every change of the local pad state when checking a layout.
- See [Where are my saves?](#where-are-my-saves) for save locations, automatic migration from older versions, and backups.

## Where are my saves?

- **Each version has its own saves.** The paths below are those of the USA version. Europe uses `GC\EUR\Card A` and `GC\SRAM.EUR.raw`, Japan `GC\JAP\Card A` and `GC\SRAM.JAP.raw`, with backups in `GC\Backups\EUR` and `GC\Backups\JAP`. One version never reads or changes the saves of another.
- **Standalone and portable runs** (`MP7RecompPortable.exe`, `Play.bat`, or launching `MP7NativeHost.exe` directly): saves live in `Documents\My Games\Mario Party 7 Recompiled\` — `GC\USA\Card A\*.gci` and `GC\SRAM.raw` (resolved via Windows' Documents known folder, so OneDrive/redirected Documents folders work automatically). Storing saves outside the install folder means updating or extracting into a new folder will not lose your progress.
- **RecompLauncher:** saves stay in `{data}\GC\USA\Card A\*.gci` and `{data}\GC\SRAM.raw` (RecompLauncher passes `--save-dir {data}`, which also keeps its built-in save backups working).
- **Custom location:** pass `--save-dir <folder>` (the folder containing `GC\`) to override the default save location.
- **Automatic copy from older versions:** on first launch with no Mario Party 7 save in the active save folder, `MP7NativeHost` automatically looks for your newest valid `GP7E` `.gci` save in `{user}\GC\USA\Card A`, `%LOCALAPPDATA%\MP7Recomp\GC\USA\Card A`, and `<install>\user\GC\USA\Card A`, and **copies** it (along with `GC\SRAM.raw` from the same folder) forward. Source files are never moved, renamed, or deleted; a `GC\migrated-from.txt` note records what was copied.
- **Automatic backups:** before the first memory-card write of each play session, your current `Card A\*.gci` files and `SRAM.raw` are backed up to `GC\Backups\<YYYYMMDD-HHMMSS>\`. The newest 10 backups are kept automatically.
- **Raw `.raw` memory cards:** `MP7NativeHost` uses GCI folder saves and does not read raw `GC\MemoryCardA.USA.raw` files directly. If you have an older raw memory card, open it in Dolphin's **Tools → Memory Card Manager**, export your Mario Party 7 `.gci` file(s), and copy them into `GC\USA\Card A\` inside your saves folder.

## Save States

- **Hotkeys (solo play):** press **Shift+F1** through **Shift+F8** to save to slots 1–8, and **F1** through **F8** to load from slots 1–8. You can also launch directly into a state with `--load-state <file>`.
- **Storage:** save states are stored in `{user}\StateSaves\<GameID>.slot<1-8>.gp7state` (for example `GP7E01.slot1.gp7state`). Old Dolphin save states from v0.3.6 (`.s01`, `.sav`) in the same folder are left untouched and cannot be loaded in the native host.
- **Compatibility:** save states carry across game updates as long as they are for the same region, disc revision, platform, and audio/video class (Null vs GPU). States saved in a different picture format (4:3 vs 16:9), internal resolution, anti-aliasing mode, or GPU renderer warn on the first press of **F1–F8**; press the same key again within 6 seconds to load anyway. Loading a 4:3 state in 16:9 (or vice versa) switches the picture format for the current session only without changing `config.ini`. Truncated, corrupt, or newer-version files are refused cleanly without disturbing the running game.
- **Memory card safety:** loading an older save state never overwrites or rolls back your real `.gci` memory card saves on disk.
- **Netplay & Achievements:** save states are disabled in netplay. Loading a save state marks the session as casual for Recomp Achievements (`savestate`).

## Graphics Settings

All graphics options live in the **Display** group of the game's page in RecompLauncher (Show Advanced Options reveals the scaling filter). Without the launcher, edit the `[Video]` section of `config.ini` in your user folder (`{data}` under RecompLauncher, `dist/MP7Recomp-native-<date>/user/` for source builds, or `user/` for portable installs). Settings are read on every launch and saved between launches.

| Key | Values | Default | What it does |
| --- | --- | --- | --- |
| `resolution` | `640x528` (1x), `1280x720` (2x), `1920x1080` (3x), `2560x1440` (4x), `3840x2160` (6x), `5120x2880` (8x), `auto` | `1280x720` | Internal rendering resolution. `auto` picks the largest multiple of the native resolution that fits the window. The window or fullscreen size is separate. |
| `aspect_ratio` | `auto` (Original 4:3), `16:9`, `stretch` | `auto` | `auto` keeps the original 4:3 picture. `16:9` (experimental, see below) turns on a game patch that widens the 3D view and moves the HUD to the new screen edges, so nothing is stretched. `stretch` (Stretch to Window) fills the window and distorts the image. |
| `antialiasing` | `none`, `msaa2`, `msaa4`, `msaa8`, `ssaa2`, `ssaa4`, `ssaa8` | `none` | MSAA smooths polygon edges. SSAA also smooths textures and alpha-tested edges and costs more. If your GPU doesn't support the chosen sample count, anti-aliasing turns off. |
| `anisotropic_filtering` | `default`, `2x`, `4x`, `8x`, `16x` | `default` | Sharper textures at steep viewing angles. |
| `scaling_filter` | `default`, `bilinear`, `bicubic`, `sharp_bilinear`, `area` | `default` | How the image is scaled to your screen. |
| `vsync` | `true`, `false` | `false` | `true` removes tearing on fixed-refresh monitors. Leave it `false` on VRR (FreeSync / G-Sync) displays for the lowest input lag. |
| `shader_mode` | `hybrid`, `async_skip` | `hybrid` | Shader compilation mode (see above). |
| `fullscreen`, `show_fps_in_title` | `true`, `false` | `true`, `false` | Window mode and FPS counter. |

To restore the default graphics settings, use **Reset to Default** in RecompLauncher. It resets resolution, aspect ratio, anti-aliasing, filtering, V-Sync, shader mode and the FPS counter, and keeps your backend, window mode, controllers and netplay settings. Without the launcher, delete the `[Video]` section of `config.ini` (this also resets the backend and window mode).

**Frame rate.** The USA and Japanese versions of Mario Party 7 run at 60 FPS, and its game logic, animations, cutscenes and input are timed to the 60 Hz video signal. The recomp always runs at that native 60 FPS. Running it faster speeds up the whole game rather than adding frames, and the community 30 Hz code is known to break some minigames, so neither is offered as an option. V-Sync and VRR only change how those 60 frames reach your screen.

**The European version runs at 50 Hz.** It has no 60 Hz mode, on a GameCube either: Nintendo retimed the game for 50 Hz, so it plays at the right speed with 50 instead of 60 fields per second. There is no option to change that.

**Language (European version).** English, German, French, Spanish and Italian: pick one in the settings window (**Display** tab, shown for the European version only) or in RecompLauncher, or set `language=german` under `[Game]` in `config.ini` (`english`, `german`, `french`, `spanish`, `italian`). `--language german` sets it for one start. This is the console's language, which the game uses until there is a save; the save then keeps its own language, and you change it under **LANGUAGE** on the game's title screen. The USA and Japanese versions ignore it.

**Widescreen notes (experimental).** The 16:9 patch is the community code from Dolphin's game settings database. The library with the recompiled overlays contains a recompiled version of it. Avoid combining it with SSAA. During Online Netplay it is turned off (4:3 is used) so that all players' game memory stays identical.

## Cheat Codes (Gecko / Action Replay) and Mods

Codes go in `GameSettings/GP7E01.ini` (`GP7P01.ini` for the European, `GP7J01.ini` for the Japanese version; codes for one version don't work in another) in your user folder (`{data}/GameSettings/` under RecompLauncher, `user/GameSettings/` for portable installs), in the same format as Dolphin's game settings, so a file from Dolphin or from older versions keeps working:

```ini
[Gecko]
$My code [me]
04XXXXXX YYYYYYYY
[Gecko_Enabled]
$My code
[ActionReplay]
$My AR code
XXXXXXXX YYYYYYYY
[ActionReplay_Enabled]
$My AR code
```

- Codes are applied once per frame. Data codes work: Gecko `00`-`08` writes (also through `po`), `20`-`2E` conditionals with `E0`/`E2`, base/pointer codes `40`/`42`/`44`/`48`/`4A`/`4C`; Action Replay writes, pointer writes, add, conditionals and fill-and-slide, decrypted or encrypted.
- Codes that change the game's code don't work: the game no longer runs its PowerPC code. Insert-ASM (`C2`), execute (`C0`), branch (`C6`), `F2`/`F4`, and writes into the program or a loaded board/minigame. Each one logs `[codes] <name>: changes game code, not supported in the recompiled version`, and the other codes keep working. Gecko registers, loops and gotos aren't supported either.
- With codes on, achievements unlocked in that session count as Casual. In Online Netplay all players need the same codes; a player whose codes differ can't join (exit code 12).
- 16:9 isn't a code here: use `aspect_ratio=16:9`.
- **Mods:** `.mgm` code mods were for older versions and aren't loaded. The program logs a `[mods]` line for each one it finds in `Mods`.

## Troubleshooting

- **`Visual Studio 2022 ... was not found`**: Install Visual Studio 2022 (or Visual Studio Build Tools) with the **Desktop development with C++** workload and Windows 10/11 SDK.
- **Slow frame rate on MSVC**: Install LLVM/Clang (`scoop install llvm`) and re-run `python setup.py --skip-extract --toolchain clang`. Clang `-O3` + ThinLTO is significantly faster than MSVC for the generated C chunks.
- **Extracting `.rvz` files**: `setup.py` supports `.rvz` directly (either via `pip install zstandard`, or automatically via ModernGekko's built-in extractor).
- **Build fails with errors about missing `vsync` or `shader_mode` members**: The ModernGekko/Dolphin patches in `patches/` were not applied. Re-run `python setup.py`, which applies them automatically, or apply them by hand as shown in [Building manually with CMake](#building-manually-with-cmake).
- **`Failed to apply patch ...`**: The submodules are at a different commit or have local edits. Run `git submodule foreach --recursive git checkout -- .` and `git submodule update --init --recursive`, then re-run `setup.py`.
- **The app opens without the game configured after moving or deleting the source folder**: Copy `user\Game\` from your staged build as shown in [Option C](#option-c-build-from-source-then-move-the-build-to-another-drive), step 3, or open `MP7RecompPortable.exe` and extract your disc again.
- **`robocopy` printed a long log; did it work?**: Check the `FAILED` column of the summary (it should be `0`) and `echo %ERRORLEVEL%` (0 to 7 is success). Add `/NFL /NDL /NP /NJH` to hide the per-file listing.
- **`The process cannot access the file because it is being used by another process` when deleting a folder**: A terminal, Explorer window, or the game is still using it. Close them, or run `cd /d C:\` in the terminal, then delete again.
- **First-run shader hitching**: Vulkan shaders are compiled once and cached in `user/Cache/Shaders` (or `{data}/Cache/Shaders` under RecompLauncher). Subsequent launches load from cache.
- **Reporting a crash, freeze, or slowdown**: Export the log from RecompLauncher (or attach `Logs/host.log` from your data folder). Recent sessions rotate to `host-1.log`–`host-5.log`. If the game crashed, also attach the newest `Logs/crash-*.txt` (and `.dmp` on Windows). The startup `[report]` lines list the version, OS, free disk space, region, compiled pack count, and stamps; `[session]` lines summarize FPS, frame spikes, shaders, memory, and current scene every 60 seconds; `[watchdog]` lines flag stalls over 10 seconds.

## RecompLauncher Integration & Releases

This project ships a schema-validated `recomplauncher.json` manifest and a headless native setup helper (`MP7RecompPrepare`) so players can install, configure, and play through [RecompLauncher](https://github.com/elripalda/RecompLauncher) (including Easy Setup, disc checks, in-launcher video/audio settings, Big Picture mode, save backups, and a Logs shortcut).

To package a clean, zero-game-data GitHub Release zip with `recomplauncher.json` at the top level:

```bash
python tools/package_release.py --version 0.1.0 --zig path/to/zig-windows-x86_64-0.14.0
```

`--zig` is the unpacked [Zig 0.14.0](https://ziglang.org/download/#release-0.14.0) download for your system. It goes into the archive so that setup works offline. `--no-zig` leaves it out, and players' setup then downloads it.

This creates `dist/MP7Recomp-v0.1.0-Windows-x64.zip`, validates `recomplauncher.json` against the official RecompLauncher JSON schema, verifies that zero copyrighted game files or compiled game modules are included, and prints the archive SHA-256.

## Supported Discs

| Region | Disc ID | Revision | Retail Size | CRC-32 | `main.dol` SHA-256 | `StaticRecompIdlePC` |
| --- | --- | --- | --- | --- | --- | --- |
| USA | `GP7E01` | Rev 1 | `1,459,978,240` | `8582361b` | `57946fbbc2f24907dca8d77690c05150a0eb014e87f0335e51e4d978a2361a74` | `0x800A5248` |
| Europe | `GP7P01` | Rev 0 | `1,459,978,240` | `a543adbc` | `5e3316a7468398e8ac16c1cd163db6bf3c1367c651720b913c5d001f8f5ccee4` | `0x800AA194` |
| Japan | `GP7J01` | Rev 0 | `1,459,978,240` | `78c91bb8` | `f24da56cadf836ac1b7afd1f1ed89b0ca0ae2c4a6089a012d826e30b39b8c0c1` | `0x800A57D4` |

*Setup rejects any other disc, including USA Rev 0; support for that one may come later. One install folder holds one version: setting up another disc replaces the extracted game, and the saves of both stay.*

## Repository Layout

```text
config/GameSettings/GP7E01.ini   Mario Party 7 runtime & GX/EFB settings
config/regions/                  Addresses, hook lists and 16:9 patches of the European and Japanese versions
config/overlay_patches.txt       Resolved 16:9 patches for setup (made by tools/gecko_patches.py --table)
lib/ModernGekko/                 Submodule: ModernGekko runtime + RecompCore + DolRecomp
tools/gcdisc.py                  GameCube ISO/RVZ inspector and extractor
tools/find_idle_loops.py         Detects OSThread::SelectThread idle PC from main.dol
tools/verify_clean_repo.py       Verifies zero copyrighted game data is tracked in Git
patches/                         Required ModernGekko & Dolphin source patches (applied by setup.py)
setup.py                         End-to-end build, extract, recompile, and stage script
play.py                          Old developer script (still targets the previous dist/MP7Recomp/ layout)
```

## Credits & License

- **[DolRecomp](https://github.com/ExpansionPak/DolRecomp)** — PowerPC Gekko static recompiler (GPL-3.0)
- **[ModernGekko](https://github.com/ExpansionPak/ModernGekko)** & **[RecompCore](https://github.com/ExpansionPak/RecompCore)** — Native GameCube runtime (GPL-3.0 / Dolphin GPL-2.0+)
- **[GameCube Static Recomp Guide](https://github.com/Spaced1127/GameCube-Static-Recomp-Guide)** — Reference methodology for `StaticRecompIdlePC`, Clang module compilation, and clean distribution

This repository is licensed under the **GNU General Public License v3.0** (`LICENSE`), matching ModernGekko and DolRecomp.
