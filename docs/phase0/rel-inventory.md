# REL inventory and decomp symbol cross-check (GP7E01, revision 1)

Date: 2026-12-14. Static analysis only: the game was not run. Per-file data is in [`rel-inventory.csv`](rel-inventory.csv).

**Inputs.** `work/game/sys/main.dol`, the 129 files in `work/game/files/dll/`, and `mariopartyrd/marioparty7` at commit `f5ea780d` (`symbols.txt` and `splits.txt` for the DOL and every REL). All 130 SHA-1 hashes match the decomp's `config.yml`.

**Method.** Scripts parsed the DOL and REL headers, section tables, relocations and raw instruction words directly. A copy of the built `dolrecomp.exe` (default C backend, `--gamecube`) converted every file to a temp folder for sections 3 and 4.

## 1. Inconsistencies with the plan

| # | Plan or hand-off says | Found | Evidence |
|---|---|---|---|
| 1 | A3: "dtk/DolRecomp detect `lis/addi/lwzx/mtctr/bctr` patterns and the generator emits a native `switch`"; unresolved tables need config overrides. Section 8 lists missed jump tables as a risk. | DolRecomp has no jump-table detection. `bctr` sets `pc = ctr` and returns to the dispatcher. It doesn't need detection today, because every instruction address is a dispatch entry. The risk appears only if the entry list is trimmed or native switches are added. | `PPC_OP_BCCTR` in `emitter.c`; the generated `case` lists hold all 586,144 DOL and 2,925,500 REL instruction addresses (section 4). |
| 2 | 1b, open question 3: the RELs' 3,000 "unknown" words are the known gap. `main.dol` isn't mentioned. | The REL words are harmless. `main.dol` is the real gap: it reports 0 unknown, but **304 decoded instructions are still sent to the runtime's interpreter hook**. 11 of them are cache operations mostly in the `DC*`/`IC*` range functions. That conflicts with the "no interpreter" goal until they are handled. | Section 3. |
| 3 | 1b: "Boundaries are useful everywhere" | At least one of the 46,101 ranges is wrong: `BranchComChoiceGet` (`0x8021DBB4`) is 8 bytes too short. Its last two instructions (`0x8021DD68`, `0x8021DD6C`: stack restore and return) belong to no symbol. A generator that cuts by symbol size would run off its end. | Section 2. |
| 4 | A2 step 3: "`_prolog`/`_epilog`/`_unresolved` calls go to the native functions" | No REL has an `_unresolved` function. The header's section index for it is 0 in all 129 files. | REL headers. |
| 5 | A2 step 2: the relocation table names every instruction that refers to an address | True for absolute addresses and calls into `main.dol`. Calls inside a REL (84,261 `bl`) have no relocation. They are already PC-relative, so the generator must resolve them by decoding. | No self-relocation of type REL24 exists. |
| 6 | 1b: "24 in most RELs" | Exactly 24 in 125 RELs and 0 in four: `actmanDLL`, `motchkDll`, `sequencedll`, `test8dll`. | Section 3. |
| 7 | 1b: names are useful "only in part" | For RELs they are useless. All 36,141 game functions have placeholder names. The 1,008 named ones are only `_prolog`, `_epilog` and six compiler register-save helpers. No REL `splits.txt` gives source-file ranges. | Section 2. |
| 8 | B1 and A4 don't mention threads created by RELs (an omission, not an error) | 32 minigame RELs import the OS thread and semaphore calls, including `OSCreateThread`, `OSCancelThread` and `OSSuspendThread`. The thread work can't be tested with boards and menus alone. | Section 5. |

The REL imports are **not** the whole HLE surface. RELs reach 106 OS, VI and GX functions. `main.dol` game code brings the hardware-facing total to about 298 (section 5).

These plan figures were confirmed: 129 files, 16,893,248 bytes in total, 11,702,000 executable bytes, 2,925,500 instructions, 8,952 DOL functions with 3,754 placeholders, imports only from module 0 and self, and 149 overlay-return/call/goto calls from RELs.

## 2. Symbol completeness

Totals over the 129 RELs:

| Item | Total | Smallest | Largest |
|---|---:|---:|---:|
| File size | 16,893,248 | 4,728 | 364,132 |
| Executable bytes | 11,702,000 | 2,412 | 232,604 |
| Data bytes (`.ctors`, `.dtors`, `.rodata`, `.data`) | 985,943 | 164 | 265,441 |
| BSS bytes | 787,750 | 4 | 222,652 |
| Relocations | 520,665 | 232 | 17,945 |
| Functions | 37,149 | 9 | 942 |
| Placeholder names | 36,141 | 7 | 934 |
| Distinct `main.dol` symbols imported | 1,546 in the union | 23 | 351 |

CSV notes: the relocation count leaves out section, end and padding records. An "imported symbol" is a distinct module-0 target address. `_prolog` and `_epilog` are given as an offset in `.text`, since RELs have no fixed address. They match the decomp in all 129 files.

Tiling of executable sections by function ranges:

- **RELs:** complete. 37,149 functions cover every byte of all 129 `.text` sections, with no gaps and no overlaps.
- **DOL `.text`** (`0x80005920`, 2,334,912 bytes, 8,938 functions): no overlaps. Three gaps:
  - `0x8010547C`, 4 bytes, zero padding.
  - `0x8021DD68`, 8 bytes, **code** (item 3 above).
  - `0x8023F9D0`, 16 bytes, zero padding at the end.
- **DOL `.init`** (`0x80003100`, 9,664 bytes, 14 functions): no overlaps. Two gaps:
  - `0x800035E4`–`0x80005518`, 7,988 bytes. This is the debugger's exception vector table, marked by labels. 377 of its 1,997 words are non-zero. It is a template that is copied elsewhere, not called in place.
  - `0x8000561C`–`0x800056C0`, 164 bytes, the linker's copy and clear tables (data, and labelled as data).

Checks that the boundaries are right, not just complete:

- Every direct call lands on a function start, apart from calls into the register save/restore helpers. Those are entered mid-function by design: 2,255 calls in the DOL, 18,777 in the RELs. The decomp labels each entry point in both.
- One more exception is a `bla 0x60` in `fn_8009E210` (DOL), a template copied to low memory.
- Every REL relocation that points into code lands on a function start or is a jump-table entry. There are no other mid-function targets.
- No REL function ends without a branch or return, and none has code after a return that nothing reaches. The DOL has 59 such unreached spots (38 in libraries, 21 in game code). The most common ones are a lone branch or return, which fits dead compiler output. They were not checked one by one.

Other points for the `--map` converter:

- Four DOL function names occur twice (`PadADConv`, `AlarmHandler`, `msmStreamSlotInit`, `CapsuleCall`), so names need an address suffix.
- `splits.txt` covers game code only. The SDK, MusyX, runtime, debugger, mic and speech libraries (`0x8009D7E0`–`0x801450B0`, 2,245 functions, 977 placeholders) have no file ranges.
- `0x8023CF6C`–`0x8023F9D0` (`kerent.c`) is 2,713 single-branch stubs. Nothing in the DOL branches or points to them and no REL imports them. 53 of them "branch" to data addresses. They can be skipped, or kept but excluded from call-graph and tail-call analysis.

## 3. The "unknown" words

**RELs: harmless.** They are real instructions, but for a different CPU.

- All 3,000 are AltiVec vector loads and stores: 1,500 `lvx` and 1,500 `stvx`. The GameCube CPU has no AltiVec unit.
- They sit only in the compiler runtime helpers `_savevr` and `_restorevr`, 12 in each, in 125 RELs.
- No branch from outside and no relocation refers to either helper in any REL, so nothing calls them.
- DolRecomp emits an interpreter call for each one. A strict build can make them a trap or leave both functions out.

**`main.dol`: no AltiVec, but two things are hidden by the "0 unknown" message.**

1. 1,644 words are counted as "embedded data": 1,630 zeros and 14 non-zero. 1,639 are in the two `.init` gaps and 5 are the zero padding in `.text`. None is an instruction, but the rule is a guess (zero, primary opcode 0, or printable text). It would also hide a real unsupported word of that shape. It is not applied to RELs.
2. 304 **known** instructions are emitted as `ppc_fallback_instruction`, which the host runs in an interpreter hook:

| Where | Count | What |
|---|---:|---|
| Exception vector template in `.init` | 92 | 90 special-register moves and 2 cache operations, not run in place |
| `__flush_cache` (startup) | 2 | Cache operations |
| `.text` | 199 | Special-register moves: debugger save/restore, `PPCM*` helpers, memory-protection setup, exception handlers, cache enable |
| `.text` | 11 | Cache operations: `DCStoreRange`, `DCStoreRangeNoSync`, `fn_8009F9F8`, `DCFlushRange`, `DCFlushRangeNoSync`, `DCInvalidateRange`, `LCDisable`, `ICInvalidateRange`, `fn_80103AF8` (3) |

The range cache functions run in normal play: 55 RELs import at least one of them, 43 import `DCStoreRangeNoSync`. The host gives these a short path, but still counts them as hook fallbacks (`hook_fb`), separately from `fallback=`. The 304 sites are the full list for this build. The RELs contain no others besides the AltiVec words.

## 4. Indirect control flow

Counted from raw words in executable sections.

| | `bctr` | `bctrl` | `blrl` |
|---|---:|---:|---:|
| `main.dol` game code | 47 | 163 | 4 |
| `main.dol` libraries | 50 | 86 | 409 |
| `main.dol` `.init` | 0 | 0 | 1 |
| **`main.dol` total** | **97** | **249** | **414** |
| **129 RELs total** | **320** | **1,705** | **0** |

**`bctr`: all 417 are explained.**

- **DOL:** 96 jump tables with 1,940 entries, plus 1 C++ member-pointer call thunk (`__ptmf_scall`, branch at `0x800F4694`).
- **RELs:** 156 jump tables with 2,267 entries, in 72 RELs. The other 164 have no table: 41 RELs each carry the same four member-pointer thunks. Their bytes are identical in all 41 files, so one HLE or recompiled version covers them. Their targets come from run-time data and can be a function in the REL or in `main.dol`.

How this was established: registers were tracked through each function to find the table address behind each `bctr`. The length comes from the bounds check before it. For all 252 tables:

- every entry points into the same function;
- in RELs, every entry has its own relocation;
- the decomp has an object of exactly the same size at that address. Five DOL tables lack a `jumptable_` name: `0x802468DC`, `0x80266204`, `0x80267E9C`, `0x80270010`, `0x80270C38`.

Counting relocations or code pointers alone isn't enough. Adjacent tables in one function run together (5 cases in RELs, several in the DOL), so the bounds check or the decomp size is needed.

**Dispatch coverage.** In today's C output, every function start (8,952 and 37,149), every jump-table target and every return address is a valid entry. No misses were found.

**`bctrl`/`blrl`.** These calls go through function pointers. Where each pointer comes from was not resolved. Apart from jump-table entries, all code addresses that the RELs store or load are function starts, so a table of function starts is enough for pointers that come from the RELs. Pointers computed at run time weren't proven.

## 5. What the RELs import from `main.dol`

1,546 distinct addresses: 1,438 functions and 108 data addresses. Functions are referenced 93,905 times, of which 93,763 are direct calls. 370 functions are used by only one REL. Six imported functions have placeholder names: `fn_800F6464` (32 RELs), `fn_800821B0` (12), `fn_800A7FB0` (7), and `fn_800A7A8C`, `fn_801567E0`, `fn_80156A14` (1 each).

Number of library functions reached directly:

| Library | Functions in `main.dol` | Used by RELs | Used by `main.dol` game code | Either |
|---|---:|---:|---:|---:|
| OS (with `PPC*`, cache) | 215 | 26 | 60 | 68 |
| GX | 193 | 76 | 101 | 113 |
| VI | 23 | 4 | 13 | 13 |
| DVD | 90 | 0 | 11 | 11 |
| CARD | 90 | 0 | 18 | 18 |
| PAD | 21 | 0 | 7 | 7 |
| SI | 27 | 0 | 2 | 2 |
| AI | 20 | 0 | 8 | 8 |
| AR/ARQ | 17 | 0 | 7 | 7 |
| DSP | 13 | 0 | 0 | 0 |
| EXI | 24 | 0 | 0 | 0 |
| MusyX | 391 | 0 | 51 | 51 |
| **Hardware-facing subtotal** | | **106** | | **298** |
| MIC | 40 | 0 | 12 | 12 |
| THP video | 22 | 0 | 3 | 3 |
| DEMO | 7 | 0 | 2 | 2 |
| Speech library | 673 | 0 | 33 | 33 |
| MTX (maths) | 49 | 36 | 31 | 42 |
| C/C++ runtime | 169 | 24 | 51 | 61 |

- MTX, the C runtime, THP and the speech library are ordinary code. They can be recompiled and don't need HLE.
- DSP and EXI are used only by other libraries (MusyX, CARD, MIC, the debugger). They need no HLE if those libraries are replaced at their own entry points.
- "Game code" here means everything outside the library range and the stub table. The count covers direct branches and function addresses built in code. No data that the decomp assigns to a game file holds a library function pointer.

**OS functions used by RELs** (number of RELs): `OSReport` 54, `DCStoreRangeNoSync` 43, `OSGetTick` 42; `OSCreateThread`, `OSResumeThread`, `OSSuspendThread`, `OSCancelThread`, `OSGetCurrentThread`, `OSGetThreadPriority`, `OSIsThreadTerminated`, `OSInitSemaphore`, `OSWaitSemaphore`, `OSSignalSemaphore` 32 each; `DCFlushRangeNoSync` 12, `OSGetTime` 10, `DCInvalidateRange` 9, `PPCSync` 8, `OSTicksToCalendarTime` 3; `OSGetLanguage`, `OSGetResetCode`, `DCFlushRange`, `OSGetSoundMode`, `OSSetProgressiveMode` 2 each; `OSSetSoundMode`, `DCStoreRange`, `OSGetProgressiveMode` 1 each.

**VI used by RELs:** `VIConfigure`, `VIFlush`, `VIGetDTVStatus`, `VIGetTvFormat`, 2 each.

**RELs that use OS threads:** `m701`, `m702`, `m708`, `m709`, `m711`, `m716`, `m720`, `m722`, `m725`, `m726`, `m727`, `m730`, `m731`, `m732`, `m735`, `m737`, `m739`, `m741`, `m745`, `m748`, `m749`, `m751`, `m752`, `m753`, `m756`, `m761`, `m777`, `m779`, `m781`, `m782`, `m783`, `m784`. The same 32 files import `fprintf` and the C library's assert function, which suggests one shared library linked into each.

**GX used by RELs:** 57: `GXSetNumTevStages`, `GXSetNumTexGens`, `GXSetTevOrder`; 54: `GXSetNumChans`; 51: `GXSetChanCtrl`; 50: `GXSetZMode`; 49: `GXClearVtxDesc`, `GXLoadPosMtxImm`, `GXSetBlendMode`, `GXSetTevAlphaIn`, `GXSetTevAlphaOp`, `GXSetTevColorIn`, `GXSetTevColorOp`; 47: `GXBegin`, `GXSetCullMode`; 45: `GXSetTexCoordGen2`; 41: `GXSetAlphaCompare`; 40: `GXSetVtxDesc`; 38: `GXSetVtxAttrFmt`; 36: `GXSetZCompLoc`; 35: `GXSetAlphaUpdate`; 31: `GXSetTevColor`; 29: `GXSetColorUpdate`; 26: `GXGetTexBufferSize`; 23: `GXLoadTexMtxImm`; 21: `GXSetIndTexCoordScale`, `GXSetIndTexMtx`, `GXSetIndTexOrder`, `GXSetNumIndStages`, `GXSetTevIndWarp`; 18: `GXCopyTex`, `GXSetArray`, `GXSetTexCopyDst`, `GXSetTexCopySrc`; 17: `GXCallDisplayList`, `GXInitTexObj`, `GXLoadTexObj`; 16: `GXInitTexObjLOD`, `GXSetVtxDescv`; 15: `GXSetTevOp`, `GXSetVtxAttrFmtv`; 14: `GXPixModeSync`, `GXSetTevDirect`; 13: `GXSetFog`; 9: `GXSetProjection`; 8: `GXBeginDisplayList`, `GXEndDisplayList`; 7: `GXSetTevKColor`, `GXSetTevKColorSel`, `GXSetTexCoordScaleManually`; 5: `GXSetLineWidth`; 4: `GXSetDstAlpha`; 3: `GXResetWriteGatherPipe`, `GXSetScissor`, `GXSetViewport`; 2: `GXDrawCylinder`, `GXDrawSphere`, `GXGetTexObjFmt`, `GXInitTexObjCI`, `GXInitTlutObj`, `GXLoadTlut`, `GXSetChanAmbColor`, `GXSetChanMatColor`, `GXSetTevKAlphaSel`; 1: `GXDrawDone`, `GXGetProjectionv`, `GXGetTexObjData`, `GXGetTexObjHeight`, `GXGetTexObjWidth`, `GXGetVtxDescv`, `GXSetCopyClear`, `GXSetCopyFilter`, `GXSetPixelFmt`, `GXSetProjectionv`, `GXSetTevSwapMode`, `GXSetTevSwapModeTable`.

**Extra hardware functions used only by `main.dol` game code:**

- OS: `PPCHalt`, `OSGetConsoleType`, `OSInit`, `OSCreateAlarm`, `OSSetAlarm`, `OSAllocFromHeap`, `OSAllocFixed`, `OSSetCurrentHeap`, `OSInitAlloc`, `OSCreateHeap`, `OSCheckHeap`, `OSDumpHeap`, `OSGetArenaHi`, `OSGetArenaLo`, `OSSetArenaHi`, `OSSetArenaLo`, `LCEnable`, `LCDisable`, `OSSetErrorHandler`, `OSDisableInterrupts`, `OSEnableInterrupts`, `OSRestoreInterrupts`, `OSLink`, `OSUnlink`, `OSInitMessageQueue`, `OSSendMessage`, `OSReceiveMessage`, `OSGetPhysicalMemSize`, `OSGetConsoleSimulatedMemSize`, `OSResetSystem`, `OSGetResetButtonState`, `OSInitStopwatch`, `OSStartStopwatch`, `OSStopStopwatch`, `OSCheckStopwatch`, `OSResetStopwatch`, `OSInitThreadQueue`, `OSYieldThread`, `OSSleepThread`, `OSWakeupThread`, `OSSetThreadPriority`, `OSSetIdleFunction`
- VI: `VISetPreRetraceCallback`, `VISetPostRetraceCallback`, `VIInit`, `VIWaitForRetrace`, `VIConfigurePan`, `VISetNextFrameBuffer`, `VISetBlack`, `VIGetRetraceCount`, `VIGetNextField`
- GX: `GXInit`, `GXInvalidateVtxCache`, `GXSetDrawSync`, `GXSetDrawDone`, `GXWaitDrawDone`, `GXSetDrawSyncCallback`, `GXAdjustForOverscan`, `GXSetDispCopySrc`, `GXSetDispCopyDst`, `GXGetYScaleFactor`, `GXSetDispCopyYScale`, `GXSetDispCopyGamma`, `GXCopyDisp`, `GXInitLightAttn`, `GXInitLightAttnK`, `GXInitLightSpot`, `GXInitLightDistAttn`, `GXInitLightPos`, `GXInitLightDir`, `GXInitSpecularDir`, `GXInitLightColor`, `GXLoadLightObjImm`, `GXInvalidateTexAll`, `GXSetTevIndTile`, `GXSetTevColorS10`, `GXSetDither`, `GXLoadNrmMtxImm`, `GXSetCurrentMtx`, `GXSetViewportJitter`, `GXReadGPMetric`, `GXClearGPMetric`, `GXReadMemMetric`, `GXClearMemMetric`, `GXReadPixMetric`, `GXClearPixMetric`, `GXReadVCacheMetric`, `GXClearVCacheMetric`
- DVD: `DVDConvertPathToEntrynum`, `DVDFastOpen`, `DVDOpen`, `DVDClose`, `DVDReadAsyncPrio`, `DVDReadPrio`, `DVDInit`, `DVDGetCommandBlockStatus`, `DVDGetDriveStatus`, `DVDCancelAsync`, `DVDCancel`
- CARD: `CARDInit`, `CARDFreeBlocks`, `CARDGetSectorSize`, `CARDCheck`, `CARDProbeEx`, `CARDMount`, `CARDUnmount`, `CARDFormat`, `CARDOpen`, `CARDClose`, `CARDCreate`, `CARDRead`, `CARDWriteAsync`, `CARDWrite`, `CARDDelete`, `CARDGetStatus`, `CARDSetStatus`, `CARDGetSerialNo`
- PAD and SI: `PADClampCircle`, `PADReset`, `PADRecalibrate`, `PADInit`, `PADRead`, `PADControlMotor`, `PADSetSpec`, `SIProbe`, `SISetSamplingRate`
- AI and AR: `AIRegisterDMACallback`, `AIInitDMA`, `AIStartDMA`, `AIGetDMAStartAddr`, `AISetStreamPlayState`, `AISetStreamVolLeft`, `AISetStreamVolRight`, `AIInit`, `ARAlloc`, `ARCheckInit`, `ARInit`, `ARGetBaseAddress`, `ARGetSize`, `ARQInit`, `ARQPostRequest`
- MusyX: `sndSeqGetValid`, `sndSeqPause`, `sndSeqStop`, `sndSeqContinue`, `sndSeqVolume`, `sndSeqGetMidiCtrl`, `sndFXCtrl`, `sndFXCtrl14`, `sndFXKeyOff`, `sndFXStartParaInfo`, `sndFXCheck`, `sndSendMessage`, `sndVolume`, `sndMasterVolume`, `sndOutputMode`, `sndSetAuxProcessingCallbacks`, `fn_800D8E44`, `sndStreamAllocEx`, `sndStreamADPCMParameter`, `sndStreamMixParameterEx`, `sndStreamFrq`, `sndStreamFree`, `sndStreamActivate`, `sndStreamDeactivate`, `sndPushGroup`, `sndPopGroup`, `sndSeqPlayEx`, `sndUpdateEmitter`, `sndCheckEmitter`, `sndAddEmitterParaEx`, `sndRemoveEmitter`, `sndEmitterVoiceID`, `sndUpdateListener`, `sndAddListenerEx`, `sndRemoveListener`, `sndInit`, `sndQuit`, `sndIsInstalled`, `sndSetHooks`, `sndAuxCallbackReverbSTD`, `sndAuxCallbackPrepareReverbSTD`, `sndAuxCallbackShutdownReverbSTD`, `sndAuxCallbackReverbHI`, `sndAuxCallbackPrepareReverbHI`, `sndAuxCallbackShutdownReverbHI`, `sndAuxCallbackDelay`, `sndAuxCallbackPrepareDelay`, `sndAuxCallbackShutdownDelay`, `sndAuxCallbackChorus`, `sndAuxCallbackPrepareChorus`, `sndAuxCallbackShutdownChorus`
- MIC: `MICInit`, `MICProbeEx`, `MICMount`, `MICUnmount`, `MICSetGain`, `MICGetButton`, `MICGetDeviceID`, `MICStart`, `MICStop`, `MICUpdateIndex`, `MICGetSamples`, `MICIsActive`

**All functions used by 20 or more RELs** (number of RELs, then names; within a line, most call sites first):

- **124:** `HuDataSelHeapReadNum`, `omAddObjEx`
- **120:** `Hu3DModelAttrSet`
- **119:** `Hu3DModelCreate`, `Hu3DCameraCreate`
- **118:** `Hu3DModelAttrReset`
- **116:** `sin`
- **113:** `Hu3DModelPosSet`
- **112:** `cos`
- **110:** `Hu3DModelLayerSet`, `Hu3DCameraPerspectiveSet`
- **107:** `HuAudFXPlay`, `HuMemDirectMallocNum`
- **103:** `Hu3DModelShadowSet`
- **101:** `Hu3DModelRotSet`, `WipeCreate`
- **99:** `HuSprAnimRead`, `Hu3DModelShadowMapSet`
- **98:** `Hu3DMotionTimeSet`
- **97:** `atan2`, `HuAudSStreamFadeOut`
- **96:** `Hu3DModelPosSetV`, `Hu3DJointMotion`, `_CheckFlag`
- **95:** `Hu3DCameraViewportSet`
- **94:** `HuAudBGMPlay`, `omInitObjMan`
- **93:** `WipeCheckEnd`
- **92:** `PSVECSubtract`, `Hu3DModelScaleSet`
- **91:** `Hu3DMotionEndCheck`
- **90:** `CharMotionShiftSet`
- **89:** `Hu3DModelCameraSet`
- **88:** `PSVECNormalize`
- **87:** `Hu3DMotionShiftSet`, `Hu3DMotionSpeedSet`
- **86:** `Hu3DModelLink`
- **85:** `Hu3DMotionSet`, `CharMotionCreate`
- **83:** `PSVECAdd`, `omOvlReturnEx`
- **82:** `omVibrate`
- **81:** `HuAudFXPanning`
- **79:** `Hu3DModelKill`, `Hu3DModelPosGet`
- **78:** `PSVECScale`
- **77:** `HuAudFXStop`
- **76:** `PSVECMag`, `Hu3DCameraScissorSet`
- **75:** `Hu3DModelObjPosGet`
- **74:** `Hu3DShadowPosSet`, `Hu3DGLightInfinitytSet`
- **72:** `omGameSysInit`
- **71:** `Hu3DMotionTimeGet`
- **70:** `CharEffectLayerSet`
- **68:** `Hu3DModelRotSetV`, `CharModelCreate`
- **66:** `PSMTXMultVec`, `Hu3DMotionMaxTimeGet`, `Hu3DModelHookSet`
- **65:** `CharMotionSet`, `Hu3DGLightStaticSet`
- **64:** `PSMTXConcat`, `HuAudFXVolSet`
- **63:** `memset`
- **62:** `C_MTXLookAt`
- **61:** `Hu3DModelRotGet`, `HuAudFXPlayVolPan`
- **60:** `MgSeqModeNext`, `Hu3DModelTPLvlSet`, `PSVECCrossProduct`, `CharModelVoicePanSet`, `MgActorObjectSetup`, `MgSeqCreate`
- **59:** `PSMTXRotRad`, `Hu3DCameraPosGet`, `CharMotionDataClose`, `Hu3DCameraPosSetV`, `CharModelVoiceVolSet`
- **58:** `MgTimerCreate`, `MgTimerModeOnSet`, `MgTimerParamSet`, `Hu3DCameraMotionStart`, `Hu3DHookFuncCreate`
- **57:** `frandmod`, `Hu3DMotionIDGet`, `GXSetTevOrder`, `GXSetNumTexGens`, `GXSetNumTevStages`, `HuAudJinglePlay`, `Hu3DModelCameraCreate`, `Hu3DMotionCreate`
- **56:** `Hu3DMotionShiftIDGet`, `Hu3DParticleBlendModeSet`, `Hu3DModelShadowReset`, `GMesStatGet`
- **55:** `Hu3DModelObjMtxGet`, `WipeColorSet`
- **54:** `OSReport`, `PSMTXMultVecSR`, `memcpy`, `GXSetNumChans`, `MgSeqModeChangeOff`, `MgTimerDoneCheck`
- **53:** `HuPrcVSleep`, `HuSprTexLoad`, `Hu3DModelLightInfoSet`
- **52:** `HuSprGrpMemberSet`, `HuSprGrpCreate`, `PSMTXInverse`, `Hu3DShadowMultiPosSet`, `Hu3DShadowMultiCreate`
- **51:** `GXSetChanCtrl`, `Hu3DShadowMultiTPLvlSet`, `Hu3DModelCameraInfoSet`
- **50:** `PSVECDotProduct`, `Hu3DParticleHookSet`, `GXSetZMode`, `Hu3DParticleCreate`, `Hu3DModelHookReset`
- **49:** `Hu3D3Dto2D`, `CharModelAttrSet`, `GXSetTevColorIn`, `GXSetTevColorOp`, `GXSetTevAlphaIn`, `GXSetTevAlphaOp`, `GXSetBlendMode`, `GXLoadPosMtxImm`, `GXClearVtxDesc`
- **48:** `Hu3DModelObjPtrGet`, `GMesCreate`, `Hu3DMotionCalc`, `MgTimerPosSet`
- **47:** `MgSeqModeGet`, `HuPrcChildCreate`, `GXBegin`, `GXSetCullMode`, `CharModelKill`
- **46:** `HuSprPosSet`, `HuSprCreate`, `Hu3DShadowCreate`, `Hu3DMotionKill`
- **45:** `GXSetTexCoordGen2`, `Hu3DMotionStartEndSet`, `Hu3DGLightCreate`, `MgTimerModeOffSet`
- **44:** `HuSprAnimLock`, `Hu3DMotionShiftSpeedSet`, `PSMTXCopy`, `Hu3DModelShadowMapObjSet`
- **43:** `Hu3DCameraPerspectiveGet`, `DCStoreRangeNoSync`, `Hu3DShadowMultiColSet`
- **42:** `tan`, `OSGetTick`, `HuAudFXPlayPan`, `Hu3DCameraMotionOn`
- **41:** `Hu3DCameraMotionOff`, `GXSetAlphaCompare`, `Hu3DGLightParamGet`, `Hu3DModelLightIdGet`
- **40:** `GXSetVtxDesc`, `MgActorExec`, `Hu3DModelAttrGet`, `MgTimerKill`, `Hu3DModelShadowMapReset`
- **39:** `HuSprGrpPosSet`, `MgScoreBoxPosSet`, `Hu3DGLightCreateV`
- **38:** `fmod`, `GXSetVtxAttrFmt`, `MgTimerValueGet`, `HuAudFadeOut`, `Hu3DBGColorSet`, `strcmp`, `MgActorColMapInit`
- **37:** `HuSprAttrSet`, `PSMTXRotAxisRad`, `MgScoreBoxDispSet`, `MgTimerRecordDispOn`
- **36:** `HuSprScaleSet`, `HuMemDirectFree`, `PSMTXIdentity`, `GXSetZCompLoc`, `Hu3DMotionAttrSet`, `Hu3DMotionShiftStartEndSet`, `Hu3DMotionClusterSpeedSet`
- **35:** `HuSprAttrReset`, `Hu3DMotionShapeMaxTimeGet`, `Hu3DMotionShapeTimeGet`, `GXSetAlphaUpdate`, `Hu3DShadowMultiSizeSet`, `MgSeqWinSet`, `Hu3DMotionShapeTimeSet`, `MgPlayerCreate`, `CharModelHeightGet`
- **34:** `HuPrcEnd`, `Hu3DMotionOverlayReset`, `Hu3DMotionShiftTimeGet`, `HuAudAllStop`, `Hu3DModelMotionAttrGet`, `MgTimerRecordSet`, `HuAudFXPitchSet`
- **33:** `HuPrcSleep`, `printf`, `PSMTXQuat`, `CharMotionEndCheck`, `Hu3DMotionShapeSpeedSet`, `MgScoreBoxCharColorSet`, `Hu3DMotionShapeIDGet`
- **32:** `fprintf`, `fn_800F6464`, `frandf`, `frand`, `HuWinMesSet`, `__msl_assertion_failed`, `OSIsThreadTerminated`, `CharMotionShiftIDGet`, `CharModelVoiceFlagSet`, `Hu3DShadowTPLvlSet`, `OSGetCurrentThread`, `OSGetThreadPriority`, `OSSignalSemaphore`, `OSPanic`, `PSMTXTranspose`, `Hu3DMotionNoMotSet`, `HuAudFXPlayDelayPan`, `HuAudFXPlayDelayVolPan`, `PSMTXMultVecArraySR`, `Hu3DMotionOverlayTimeSet`, `Hu3DMotionOverlayTimeGet`, `Hu3DMotionOverlayMaxTimeGet`, `Hu3DMotionOverlayEndCheck`, `OSInitSemaphore`, `OSResumeThread`, `OSWaitSemaphore`, `OSSuspendThread`, `OSCreateThread`, `OSCancelThread`
- **31:** `acos`, `GXSetTevColor`, `memmove`
- **30:** `HuSprAnimKill`, `MgPlayerPadSet`
- **29:** `__construct_array`, `GXSetColorUpdate`, `CharModelAttrReset`, `MgTimerBackColorSet`, `MgScoreBoxCreateChar`
- **28:** `HuWinAttrSet`, `HuWinDispOn`, `Hu3DMotionOverlaySet`, `C_QUATSlerp`, `HuWinInit`, `MgScoreBoxTPLvlSet`
- **27:** `__destroy_arr`, `C_QUATMtx`, `Hu3DGLightColorSet`
- **26:** `HuWinMesSpeedSet`, `MgPlayerAttrSet`, `PSMTXTrans`, `GXGetTexBufferSize`, `HuAudSStreamPlay`, `CharMotionTimeGet`
- **25:** `HuWinDispOff`, `HuWinExCreateFrame`, `HuWinBGTPLvlSet`, `PSMTXScale`, `MgPlayerAttrReset`, `HuPadStatGet`, `CharMotionMaxTimeGet`, `MgTimerPosGet`
- **24:** `MgSeqFrameNoGet`, `HuSprTPLvlSet`, `HuWinInsertMesSet`, `Hu3DParticleTPLvlSet`, `MgActorPosSet`, `omOutViewMulti`, `HuAudFXFadeOut`, `CharMotionTimeSet`
- **23:** `print8`, `HuSprGrpAttrSet`, `HuDataDirClose`, `GXLoadTexMtxImm`, `MgActorRotYSet`, `HuWinExOpen`, `CharModelItemHookGet`, `MgPlayerDespawn`, `omDelObjEx`, `Hu3DMotionShapeSet`, `Hu3DFogSet`, `MgPlayerVibrateCreate`, `MgSeqModeHookAdd`
- **22:** `HuWinPriSet`, `HuWinExClose`, `omSetStatBit`, `MgActorPosSetRaw`, `CharMotionSpeedSet`, `CharMotionKill`
- **21:** `HuSprBankSet`, `HuSprGrpAttrReset`, `rand8`, `sprintf`, `MgScorePosSet`, `GXSetTevIndWarp`, `omOutView`, `GXSetNumIndStages`, `GXSetIndTexMtx`, `GXSetIndTexOrder`, `GXSetIndTexCoordScale`, `Hu3DLayerHookSet`, `MgSeqTimerGMesIDGet`, `MgScoreDigitNumSet`, `HuPadRumbleGet`, `CharMotionShiftTimeGet`
- **20:** `HuWinHomeClear`, `MgActorPosGet`, `Hu3DParticleScaleSet`, `C_MTXLightPerspective`, `MgScoreCreate`, `MgScoreBoxCreate`, `HuPadStkDirGet`, `HuPadSubStkDirGet`, `Hu3DMotionOverlaySpeedSet`

## 6. What remains uncertain

- Nothing here was checked at run time. "Never called" for the AltiVec helpers and the stub table means no static reference exists.
- The hardware-facing total is a lower bound. SDK code inlined into game code, and direct graphics-pipe writes, don't show up as calls. Callbacks that the SDK calls back into are not listed either.
- Library borders that fall on an unnamed function (VI, PAD, GX) were placed by order in the file, so per-library totals could be off by a few. The used-function counts rely on names and are safer.
- Function boundaries in RELs come from the decomp's automatic analysis. They pass every check above, but a static function that was merged into its neighbour and is never called could still be missed.
- The DolRecomp results belong to the current build (`dolrecomp.exe`, SHA-1 `cbee9eb08d9c…`). Rerun the 304-site and dispatch checks if the generator changes.
