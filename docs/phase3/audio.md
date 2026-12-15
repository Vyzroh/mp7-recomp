# Phase 3: audio (AI, ARAM, DSP and the AX mixer)

Design for replacing Dolphin's audio devices with native code. Read with `host-and-timing.md`, which owns the scheduler, the PI interrupt model and the move of the Phase 2 handlers. Every fact is marked **[checked: where]** or **[assumed]**. Addresses are for GP7E01 revision 1. "Cycles" are CPU cycles at 486 MHz; the time base runs at cycles / 12.

## 1. How audio works today

### 1.1 Guest side

| Step | Code | Notes |
|---|---|---|
| Boot | `__OSInitAudioSystem` `8009F5E8` (from `OSInit`) | Saves 128 bytes at `0x81000000`, boots the DSP's init program and spins on DSP control and mailbox bits **[checked: disassembly in the generated C]** |
| AI init | `AIInit` `800B2140`, called by `msmSysInit` at `801473DC` | Sets handler 5 (AI DMA, `fn_800B2328`) and 8 (AI stream), calls `AISetDSPSampleRate(0)` = 32 kHz **[checked: disassembly, `hardware-access.md` section 7]** |
| ARAM init | `ARInit` `800B2864` + `ARQInit` `800B4378`, from the game (`800593D8`) and `msmSysInit` (`8014720C`) | Handler 6 (`fn_800B293C`); `ARGetBaseAddress` returns `0x4000`; the size probe `fn_800B29B4` sets `__AR_Size` (r13-27804), which `ARGetSize` returns **[checked: disassembly]** |
| DSP init | `salInitDsp` `800F1694` | Fills a task at `0x802E0DE0`: IRAM image `0x8026D3A0`, DRAM `0x802E0E40` (8 KB), init vector 16, resume vector 48, `init_cb` `800F14B0`, `res_cb` `800F14C0`, `done_cb` `800F1524`. Then `DSPInit`, `DSPAddTask`, and a busy loop at `800F1740` until `init_cb` sets r13-26808 **[checked: disassembly]**. `CARDInit` also calls `DSPInit` (`800BF4BC`); the guest's `DSPInit` returns early the second time (flag r13-27736) **[checked]** |
| AI buffers | `salInitAi` `800F1548` | Four 640-byte buffers (160 stereo samples, 5 ms each), `AIRegisterDMACallback(800F1408)`, `AIInitDMA(buffer, 640)`; output rate 32000 **[checked: disassembly]** |
| Each AI interrupt | `fn_800B2328` → callback chain: `THPAudioMixCallback` (movies only) → `msmSysServer` → `fn_800F1408` | `fn_800F1408` moves to the next buffer, calls `AIInitDMA(next, 640)`, then, if the DSP has finished the last frame (r13-26792), enables interrupts and calls the synth callback (r13-26780), else marks the frame as pending (r13-26796) **[checked: disassembly; chain order from `hardware-access.md`]** |
| Command list | `salCtrlDsp` `800F17B8` | Builds the list (`800E7754`), clears the done flag, sends `0xBABE0000 | size` (`800F17F4`) and then the list address (`800F1808`) with `DSPSendMailToDSP`, waiting on `DSPCheckMailToDSP` after each **[checked: first mail; second assumed from the same pattern]** |
| Frame done | `__DSPHandler` `800B4754` | Acks the DSP interrupt in DSP control, reads the mail. On `DSP_YIELD` with one task it sends `MAIL_CONTINUE` (`0xCDD10003`) and calls `res_cb` `800F14C0`, which sets the done flag and runs a pending frame **[checked: disassembly `800B4794`-`800B492C`]** |
| ARAM transfers | `ARQPostRequest` `800B43E8` from game code (`80059990`...) and MusyX (`800F08F8`...) | ARQ is the only caller of `ARStartDMA`; completion goes through `__ARQInterruptServiceRoutine` (callback of handler 6) **[checked: call sites in the generated C]** |
| Movies | `THPSimpleInit` around `80069F40` | Chains `THPAudioMixCallback` in front of the old AI callback. With no old callback it plays its own two 640-byte buffers (`AIInitDMA` + `AIStartDMA`); otherwise it calls the old callback, then mixes movie audio into the buffer from `AIGetDMAStartAddr` **[checked in part: disassembly `80069F78`-`8006A008`, `8006BE28`-`8006BEC0`; the mixing branch is my reading]** |

- `msmSysRegularProc` runs from the VI post-retrace callback `PadReadVSync`, not from audio interrupts **[checked: `hardware-access.md`]**.
- No REL calls any AI, AR, ARQ, DSP, `sal*` or THP function directly **[checked: `bl` targets in `build/overlays/generated`]**. All audio hardware access is in `main.dol`.
- Disc audio streaming and interrupt 8 are unused **[checked: `hardware-access.md` section 4]**.

### 1.2 Dolphin side

| Piece | Behaviour |
|---|---|
| Ucode choice | ROM HLE collects the boot mails, hashes the IRAM image and calls `UCodeFactory`; CRC `0x3AD3B7AC` creates plain **`AXUCode`** (not `AXWiiUCode`) **[checked: `UCodes.cpp` line 154, `ROM.cpp` `BootUCode`]**. CRC-specific branches: `HasLpf` is true and the `0x4E8A8B21` mixer-control and command quirks don't apply **[checked: `AX.cpp`]** |
| Mail in | A write to the low mailbox half calls `AXUCode::HandleMail` at once (`DSPHLE::DSP_WriteMailBoxLow`). The address mail runs `CopyCmdList` + `HandleCommandList`, so a whole 5 ms mix happens inside the guest's `sth` **[checked: `DSPHLE.cpp`, `AX.cpp`]** |
| Mail out | `CMailHandler::PushMail` queues the mail and schedules `INT_DSP`. AX sends `DSP_INIT` at boot (no delay) and `DSP_YIELD` **2,500 cycles** after each list **[checked: `AX.cpp` `InitializeShared`, `SignalWorkEnd`]**. The ROM ready mail `0x8071FEED` is queued without an interrupt **[checked: `ROM.cpp`]** |
| Mixer output | `OutputSamples` writes the frame as big-endian stereo into guest RAM at the address in the list. Audio leaves the DSP only through guest RAM **[checked: `AX.cpp`]** |
| Resampling | Polyphase coefficients from `dsp_coef.bin` (user folder, then `Sys/GC`), linear otherwise **[checked: `LoadResamplingCoefficients`]**. Our builds ship `Sys/GC/dsp_coef.bin` **[checked: `build/mg`, `dist/MP7Recomp`]** |
| AI DMA | `SystemTimers::AudioDMACallback` every **121,392 cycles**: one 32-byte block (8 samples) to `AudioCommon::SendAIBuffer`. The rate is 108 MHz / 3,372 = **32,028 Hz**, not 32,000 **[checked: `GetAudioDMACallbackPeriod`, `Get32KHzSampleRateDivisor`]**. At the last block it reloads address and length from the registers and raises `INT_AID`, so a 640-byte buffer gives an AI interrupt every 2,427,840 cycles (**4.996 ms, 200.2 Hz**). Enabling the DMA also raises `INT_AID` after 200 cycles **[checked: `DSP.cpp` `UpdateAudioDMA`, `AUDIO_DMA_CONTROL_LEN`]** |
| ARAM DMA | `Do_ARAM_DMA` copies at once (16 MB, mask `0xFFFFFF`) and raises `INT_ARAM` after **(length / 32) × 246 cycles** **[checked: `DSP.cpp`]** |
| Interrupts | AI, ARAM and DSP share PI cause `INT_CAUSE_DSP`; DSP control `0xCC00500A` holds status bits `0x08`/`0x20`/`0x80` with the mask bit just above each **[checked: `DSP.cpp` `UpdateInterrupts`, `DSP.h`]** |
| Host output | `Mixer::PushSamples` swaps the R/L big-endian pairs into a 32 kHz FIFO, resamples to the output rate; the backend is cubeb, else PulseAudio or ALSA, Null when headless **[checked: `Mixer.cpp`, `dolphin_runtime.cpp` line 723]**. `GP7E01.ini` sets `AudioFillGaps` and `AudioPreservePitch` **[checked]** |

Per audio frame: AI interrupt → `fn_800F1408` → synth → two mails → mix (synchronous) → 2,500 cycles → DSP interrupt → `MAIL_CONTINUE` + `res_cb`. So about **200 AI and 200 DSP interrupts per second**, plus ARAM interrupts in bursts while loading. The DSP renders into the buffer two ahead of the one playing (`800F1664`) **[checked: disassembly]**.

## 2. Native design

### 2.1 Choice

Replace the SDK functions that carry data, keep everything above them (MusyX, ARQ, `__DSPHandler`'s task logic, the AI and AR handlers, THP) as recompiled guest code, and model **one register**: DSP control at `0xCC00500A`. `host-and-timing.md` keeps `__OSDispatchInterrupt` as guest code reading PI through MMIO; it also reads DSP control, and the three handlers ack there **[checked: hardware table, handler disassembly `800B2348`, `800B295C`, `800B4774`]**. Modelling that one register (status, mask, write-1-clear acks, PI cause = status & mask) is about 30 lines and needs no rebuild. Other writes to `0xCC005000`-`0xCC0050FF` and `0xCC006C00`-`0xCC006C1F` are accepted and logged in development builds.

If the host ends up without MMIO, hook the three handler entries instead and continue in the guest code after the ack, as `mp7_hle_disc.cpp` does for `__DVDInterruptHandler`: `fn_800B2328` → `800B2358` (frame 736), `fn_800B293C` → `800B296C` (frame 736), `__DSPHandler` → `800B4784` (frame 744); each saves LR, r31 and sets r31 = r4 **[checked: disassembly]**. That needs three new hook points.

GXRuntime has no mixer and no DSP mailbox **[checked: grep of `GXRuntime/src`, `hle/`]**. `aram.c` is a flat 16 MB buffer with an invented CPU window (not needed), `audio_dma.c` is a register-level AI DMA model, `event_clock.c` is a deadline scheduler that `host-and-timing.md` may adopt. Nothing there is worth taking for this design except as reference; it is GPL-3.0-or-later, Dolphin's code GPL-2.0-or-later **[checked: SPDX headers]**.

### 2.2 Functions replaced

All of these are already hook points in `config/hle_functions.txt` **[checked]**. The two marked "new" need a hook point and so a rebuild of the main module and the overlay library (owner's OK).

| Function | Native behaviour |
|---|---|
| `__OSInitAudioSystem` `8009F5E8` (new) | Return. Nothing reads its result **[assumed]**; it restores the 128 bytes it saved **[assumed]** |
| `__OSStopAudioSystem` `8009F7A4` (new) | Stop AI DMA, clear the mixer, return |
| `AIInit` `800B2140` | Write the guest variables it sets (r13-27812...-27872, callback r13-27868 = 0, init flag -27856 **[value written not checked]**), install handlers 5 and 8 and unmask through the host's interrupt API, rate 32 kHz. Skips the sample-rate sync loop `fn_800B242C`, which spins on the AI sample counter |
| `AIRegisterDMACallback` `800B1D10` | Keep as guest code (software only) |
| `AIInitDMA` `800B1D54` | Store start (`& 0x03FFFFE0`) and length (`& ~31`) in the native "register" |
| `AIStartDMA` `800B1DDC` / `AIStopDMA` `800B1DF4` | Enable: if it was off, latch start/length, schedule `INT_AID` in 200 cycles and the first buffer end. Disable: cancel |
| `AIGetDMAStartAddr` `800B1E0C` | Return the stored start (THP relies on this) |
| `ARInit` `800B2864` | Set the variables (r13-27808 = 0, -27788, -27792 = `0x4000`, -27784, -27780 = 1), install handler 6, unmask, set `__AR_Size` to the value Dolphin's probe produced (record it once; 16 MB **[assumed]**); return `0x4000` |
| `ARStartDMA` `800B2690` | `memcpy` between MEM1 and a 16 MB ARAM buffer (Dolphin's masks), set busy, schedule `INT_ARAM` after (length / 32) × 246 cycles |
| `ARGetDMAStatus` `800B2654` | Busy bit `0x200` while a transfer is pending (no caller in `main.dol` **[checked]**) |
| `DSPInit` `800B4590` | Same flag check and variables as the guest (r13-27736, -27708...-27720), install handler 7, unmask, reset the mailbox to "ROM ready" |
| `DSPCheckMailToDSP` `800B4544` | 0 (mail is taken at once, as in Dolphin) |
| `DSPCheckMailFromDSP` `800B4554` / `DSPReadMailFromDSP` `800B4564` | Front of the outgoing mail queue / pop it; a popped mail that carries an interrupt raises the next one |
| `DSPSendMailToDSP` `800B457C` | Feed the mailbox state machine (2.3) |

`DSPAddTask`, `DSPCancelTask`, `__DSP_boot_task` and `__DSPHandler` stay guest code: past the ack they only use the four mailbox functions **[checked: disassembly `800B4D18`-`800B4E2C`]**. Installing handlers needs the host's equivalent of `__OSSetInterruptHandler` `800A19A4` / `__OSUnmaskInterrupts` `800A1DA8`; if those stay guest code, the native init writes the handler table the same way **[address of the table not checked]**.

### 2.3 The mixer (lifted from `AX.cpp`)

States: ROM (queue holds `0x8071FEED`; collect the 10 boot mails `0x80F3A001`...`0x80F3D001`, hash the IRAM image with the Ector hash), then AX. A CRC other than `0x3AD3B7AC` is an error with a log line (the card unlock ucode `0x65D6CC6F` must never get here). AX: `HandleMail` exactly as Dolphin; at boot `DSP_INIT` with an interrupt; after each list `DSP_YIELD` with an interrupt in 2,500 cycles; `MAIL_RESUME`/`MAIL_CONTINUE`/`MAIL_RESET` as Dolphin; `MAIL_NEW_UCODE` is an error.

What to copy: `AX.cpp` (843 lines), `AX.h` (214), `AXVoice.h` (610), `AXStructs.h` (322), `Core/DSP/DSPAccelerator.{h,cpp}` (about 400). Drop `AXWii*`, ucode switching and the `0x4E8A8B21` branches. What they touch and what replaces it:

| Dolphin dependency | Used for | Replacement |
|---|---|---|
| `UCodeInterface`, `DSPHLE`, `UCodes.h` | Base class, mail constants, `m_crc`, ucode switching | Standalone `AxMixer`; constants copied; CRC fixed |
| `CMailHandler` (`MailHandler.h`) | Outgoing queue, interrupt per mail | `Mailbox` (about 40 lines) with a `raise(delay_cycles)` callback |
| `Memory::MemoryManager` (`Memmap.h`) | `CopyFromEmuSwapped`, `GetPointerForRange`, reads and writes | `GuestRam` view over MEM1 with big-endian helpers (as in `mp7_hle.hpp`) |
| `DSPManager` (`HW/DSP.h`) | `ReadARAM`/`WriteARAM` in `HLEAccelerator`, interrupts | `Aram` (16 MB buffer + mask), mailbox callback |
| `Core::System` (`System.h`) | Reaching the above | A context struct passed in |
| `Accelerator` (`DSPAccelerator.h`) | ADPCM/PCM8/PCM16 decode, loop handling | Copied unchanged; needs `Common/BitField.h` |
| `PointerWrap` (`ChunkFile.h`) | `DoState` | Left out first; the runtime's savestate writer later |
| `Common/Logging/Log.h`, `Core/Core.h` (`DisplayMessage`) | Logs, missing-coefficients notice | Small macros to stderr |
| `Common/FileUtil.h`, `IOFile.h`, `Hash.h` | `dsp_coef.bin`, Adler-32, Ector hash | `std::ifstream` of `Sys/GC/dsp_coef.bin` (same file and search order); copy the two hash functions |
| `DolphinAnalytics.h` | Quirk reports | Removed |
| `CommonTypes.h`, `Swap.h`, `BitUtils.h` | Types, byte swaps | Keep (header-only) or `<cstdint>` + `std::byteswap` |

The mix stays synchronous inside `DSPSendMailToDSP`, on the CPU thread, as today. It costs about the same as in Dolphin.

### 2.4 Interrupts and timing

All events run on guest time through the host scheduler (`host.Schedule`, `host.Now` in `host-and-timing.md`), never on the host clock, so runs stay deterministic. The audio module only sets status bits in DSP control; delivery, masking and MSR.EE are the host's job. Periods: AI buffer end = length / 32 × 121,392 cycles; DSP mail as 1.2; ARAM as 1.2; AI start 200 cycles. Two things the host must allow: `fn_800F1408` enables interrupts inside the AI callback, so DSP and ARAM interrupts nest inside it; and `salInitDsp` busy-waits for `DSP_INIT` at `800F1740` **[checked: disassembly]**.

### 2.5 Host output

At each AI buffer end, copy the buffer that finished from guest RAM (it can't change any more: the DSP writes two ahead), swap to host order, turn R/L into L/R, and push to a sink:

- **SDL3** (already linked by the runner **[checked: `CMakeLists.txt` line 38]**): `SDL_OpenAudioDeviceStream` with S16, 2 channels, 32,028 Hz; SDL resamples. Keep 40-60 ms queued; nudge `SDL_SetAudioStreamFrequencyRatio` within ±0.5% from the queue level instead of dropping samples (guest time is paced by VI, the device by its own clock), and repeat silence on underrun (the `AudioFillGaps` behaviour). Volume and mute from `config.ini`. Cubeb isn't needed.
- **Null** for `--headless` and batch runs; **WAV/raw dump** for tests (2.6).

### 2.6 Memory card unlock

Not reached with a folder card. `mp7_hle_card.cpp` replaces `CARDMount` with code that fills the slot state (mounted, step 7) and never calls `__CARDUnlock` `800BFCAC`; the async mount path is called only by `CARDMount` **[checked: `Mount`, `AddCard` and its comment]**. `__CARDUnlock` is a hook point without a handler **[checked]**. It can still run when slot A is not a GCI folder (handlers return false) **[checked: `IsFolderCard`]**. Phase 3 has no emulated card, so add a guard handler on `__CARDUnlock` that logs and returns "no card"; the mixer rejects the card ucode CRC as a second guard.

## 3. Steps, sizes and tests

| # | Step | Files (new unless noted) | Lines |
|---|---|---|---|
| 1 | Lift the mixer and accelerator | `tools/audio/ax_mixer.{hpp,cpp}`, `ax_voice.hpp`, `ax_structs.hpp`, `accelerator.{hpp,cpp}`, `mailbox.hpp` | ~2,100, of which ~1,850 copied |
| 2 | Shadow test in today's runner (no device replaced) | `tools/mp7_audio_shadow.cpp`, an option in `tools/mp7_run.cpp` (changed) | ~250 |
| 3 | `--native-io audio` in today's runner: functions of 2.2 without the two new ones, events on `CoreTiming`, interrupts via `DSPManager::GenerateDSPInterruptFromDSPEmu` (public **[checked: `DSP.h`]**), output still through `AudioCommon::SendAIBuffer` | `tools/mp7_hle_audio.cpp`, `mp7_hle.hpp`/`mp7_hle.cpp`/`mp7_hle_options.hpp` (changed) | ~450 |
| 4 | AI dump and compare | `--audio-dump` in `mp7_hle_audio.cpp`, `tools/compare_audio.py` | ~60 + ~150 |
| 5 | SDL3 and null sinks with rate control | `tools/audio/audio_out.{hpp,cpp}` | ~200 |
| 6 | Phase 3 move: DSP control register, native `AIInit`/`ARInit`/`DSPInit`, the two new hook points, host scheduler | `tools/mp7_hle_audio.cpp` (changed), `config/hle_functions.txt` (changed; rebuild) | ~200 |
| 7 | `__CARDUnlock` guard | `tools/mp7_hle_card.cpp` (changed) | ~20 |

About 3,400 lines, 55% copied. Steps 1-5 need no new hook point, so no rebuild of the game module **[assumed: the current module `-734575dde8adf5d9` was built at 17:20, after `hle_functions.txt` was last changed at 16:45]**; the runner itself must be rebuilt (owner's OK).

### 3.1 Status (2026-12-14)

Steps 1-5 are done, all in `tools/gp7audio/` (own `CMakeLists.txt`, Ninja pool of 8): `gp7audio_core` (mixer, accelerator, ROM loader, mailbox; no emulator headers), `gp7audio_runner` (handlers in `audio_hle.cpp` behind `AudioHost`, emulator adapter `audio_dolphin.cpp`, SDL3 output `audio_out.cpp`), `gp7audio_tests`, `compare_audio.py`. The runner gets the parts `--native-io audio` and `--native-io audio-shadow` through `mp7::host::RegisterPart`, so no other file changed; neither is in `all`. Dumps with `GP7AUDIO_DUMP=<file>` in both modes. Output stays on the emulator's own Null backend in headless runs.

Results on m701 (start-at, 40 game seconds, headless): shadow mixer 0 of 66,836,292 bytes different over 9,944 command lists; native mode runs natively to the time limit; native vs emulator dumps identical for the first 9,634 buffers (48 s), then different, exactly as two emulator runs differ from each other (9,631 buffers). Steps 6 and 7 are not done (step 6 needs the rebuild).

### Tests (no person, no microphone)

All automatic runs use `tools/run_coverage_batch.py` / `play_native.py --start-at ... --people 0` with `--no-mic`, or the native mic with `MP7_MIC_TEST_WAV`; no capture device is opened. m788 waits for spoken numbers and needs the test WAV or a skip.

1. **Shadow mixer, bit-exact, one run.** In the Dolphin path, observer hooks that return false: on `DSPSendMailToDSP` with the address mail, run the native mixer on the same command list before Dolphin does, reading guest RAM and Dolphin's ARAM (`GetARAMPtr`) and writing into a side copy. On the next `DSPCheckMailToDSP` (`800F17F8`), compare every byte the native mixer wrote (output buffer, written-back PBs, aux uploads) with guest RAM. Report the first mismatch (frame, address, voice). Observers don't replace calls, so timing doesn't change. Pass: 0 mismatches over boot, title, a movie, all 120 batch entries.
2. **Timing model.** Same run: a native AI/AR/DSP model fed by observing `AIInitDMA`, `AIStartDMA`, `ARStartDMA` and the mails predicts each interrupt's guest time; observers on `fn_800B2328`, `fn_800B293C` and `__DSPHandler` log the real ones. Pass: identical order, times within one dispatch (about 256 cycles).
3. **AI buffer dump, both paths.** In each path, log every played buffer (index, guest time, 640 bytes) at the AI interrupt (Dolphin path: observer on `fn_800B2328`, buffer from the previous `AIInitDMA`). Compare a direct start of one minigame with computer players: exact until the first difference, then report RMS difference and cross-correlation per second. Exact equality over a whole minigame isn't expected, since each replaced call costs 100 cycles and random seeds may come from the time base **[assumed]**; it is expected until the first timing-dependent event. Write both as WAV for the owner to listen to if they want.
4. **Unit tests** (`tests/test_audio.py` driving a small test binary): ADPCM loop and end, ARAM masks, the AI period formula (121,392 cycles), mailbox boot sequence and CRC check, a recorded command list from test 1 replayed offline.

## 4. Biggest risks

1. **Nested and early interrupts.** MusyX re-enables interrupts inside the AI callback, and boot busy-waits for `DSP_INIT`. If the host delivers interrupts only at slice ends or without nesting, sound stalls or boot hangs. Test 2 shows it.
2. **Timing changes.** The AI period, the 2,500-cycle yield delay and the ARAM delay are Dolphin's guesses, not hardware facts. Keeping them identical keeps behaviour identical; changing them may change MusyX streaming and loads, as the disc delays did.
3. **Host clock drift.** Guest time follows VI pacing, the sound device its own clock. Without rate control there are clicks or growing latency; Dolphin hides this with time stretching (`AudioPreservePitch`).
4. **Rebuild needed** for the two new hook points (or three handler hooks without MMIO), which the owner must approve.
5. **Coefficients and endianness.** A missing `dsp_coef.bin` changes resampling, and the R/L order of AI samples is easy to get wrong; test 1 and the WAV check catch both.
6. **Card setups other than a GCI folder** would reach the unlock task; the guard turns that into "no card".
