# Phase 0: direct hardware access in Mario Party 7

Agent: hardware survey. Date: 2026-12-14. Disc: GP7E01, the `main.dol` and 129 RELs in `work/game/`.

## Summary

- **Game code touches one hardware register only: the write-gather pipe at `0xCC008000`.** This holds for the non-SDK part of `main.dol` and for all 129 RELs. Every other register access is in SDK or debugger code, so replacing the SDK at function level is enough, with the four exceptions in section 2.
- **The pipe doesn't always go to the GPU.** `GXBeginDisplayList` points it at a buffer in RAM. 9 DOL call sites and 14 REL call sites do this, and `w05dll` then copies the finished list with `memcpy`.
- **32 minigame RELs create their own OS threads**, which the plan doesn't mention.
- **Disc audio streaming is dead code**, including `HuAudStreamPauseOn/Off`.
- **No EFB reads, no bounding box reads, and no evidence of CPU readback** from `GXCopyTex`. Pixel metrics are dead code.
- **No REL contains a privileged or special instruction.** The "unknown" words in the RELs are AltiVec save/restore helpers that nothing calls.

## How this was done

1. An own decoder read every word of `main.dol` and the RELs (3,511,644 words). Relocations were applied first, so a constant in a REL can't be confused with a pointer.
2. For each function in the decomp's `symbols.txt` files, a flow analysis tracked register values through moves, arithmetic, masks, stack spills, branches and jump tables. It also followed values through global variables, function arguments and return values, and repeated until nothing changed.
3. Every load, store and cache instruction whose address could be a hardware address was recorded.
4. As a cross-check, every instruction that builds an upper half of `0xC000`, `0xC8xx`, `0xCC0x`, `0xCD0x`, `0xE000` or `0x0C0x` was listed separately and accounted for.
5. The counts of special instructions match the disassembly printed by a copy of `dolrecomp.exe`.

This pass agrees with section 1b on the 2,010 pipe loads in the RELs and on the absence of `0xC800` loads. It adds accesses made through globals: GX keeps its CP, PE, PI and MI bases in four variables at `0x802F35A8`-`0x802F35B4`, so most of those functions contain no hardware `lis` at all.

Names are the decomp's. Where it has only `fn_...`, the role in brackets is my reading of the code and SDK conventions.

## 1. Functions that touch hardware

All of these are SDK or debugger code. A function can appear in more than one row.

| Block | Functions | Function, address, access (r = read, w = write, c = cache op) |
|---|---|---|
| CP `0xCC000000` | 14 | `fn_800B50F8` (GX reset hook) `800B50F8` w, `GXInit` `800B542C` w, `fn_800B6364` (CP handler) `800B6364` rw, `GXSetGPFifo` `800B66A8` w, `__GXSaveCPUFifoAux` `800B687C` r, `fn_800B69D4` (FIFO control) `800B69D4` w, `fn_800B69F8` (FIFO control) `800B69F8` w, `fn_800B6A1C` (FIFO control) `800B6A1C` w, `fn_800B6A50` (FIFO control) `800B6A50` w, `fn_800B6A80` (FIFO control) `800B6A80` w, `GXSetGPMetric` `800BD690` w, `GXReadGPMetric` `800BDED8` r, `GXClearGPMetric` `800BE080` w, `GXReadVCacheMetric` `800BE550` r |
| PE `0xCC001000` | 12 | `GXPokeAlphaMode` `800B8444` w, `GXPokeAlphaRead` `800B8458` w, `GXPokeAlphaUpdate` `800B8478` rw, `GXPokeBlendMode` `800B8490` rw, `GXPokeColorUpdate` `800B84F4` rw, `GXPokeDstAlpha` `800B850C` w, `GXPokeDither` `800B8530` rw, `GXPokeZMode` `800B8548` w, `fn_800B85AC` (PE token handler) `800B85AC` rw, `fn_800B8678` (PE finish handler) `800B8678` rw, `__GXPEInit` `800B86F8` rw, `GXReadPixMetric` `800BE3A4` r |
| VI `0xCC002000` | 13 | `OSGetFontEncode` `800A17B8` r, `fn_800A3548` (VI shutdown in reset path) `800A3548` w, `OSResetSystem` `800A3590` w, `fn_800ACB9C` (VI retrace handler) `800ACB9C` rw, `__VIInit` `800ACF38` w, `VIInit` `800AD138` rw, `fn_800AE88C` (current half-line) `800AE88C` r, `fn_800AE8C8` (current field) `800AE8C8` r, `VIGetCurrentLine` `800AE9CC` r, `VIGetDTVStatus` `800AEACC` r, `__VIGetCurrentPosition` `800AED24` r, `__CARDFormatRegionAsync` `800C2FEC` r, `SISetSamplingRate` `800C88FC` r |
| PI `0xCC003000` | 14 | `__OSBootDolSimple` `800A1024` w, `__OSInterruptInit` `800A19D4` w, `fn_800A1A48` (interrupt mask setter) `800A1A48` w, `__OSDispatchInterrupt` `800A1E30` r, `Reset` `800A3470` w, `OSGetResetCode` `800A3790` r, `__OSResetSWInterruptHandler` `800A37C8` rw, `OSGetResetButtonState` `800A38BC` r, `DVDLowReset` `800A932C` rw, `GXSetCPUFifo` `800B6580` w, `__GXSaveCPUFifoAux` `800B687C` r, `__GXAbort` `800B809C` w, `GXEndDisplayList` `800BCE30` r, `fn_8010646C` (debugger interrupt) `8010646C` w |
| MI `0xCC004000` | 9 | `fn_800A1A48` (interrupt mask setter) `800A1A48` w, `__OSDispatchInterrupt` `800A1E30` r, `fn_800A2DCC` (memory-protection reset hook) `800A2DCC` w, `MEMIntrruptHandler` `800A2E08` rw, `__OSInitMemoryProtection` `800A2F8C` w, `fn_800B50F8` (GX reset hook) `800B50F8` r, `__GXAbort` `800B809C` r, `GXReadMemMetric` `800BE0E8` r, `GXClearMemMetric` `800BE2FC` w |
| DSP/AI DMA/AR `0xCC005000` | 21 | `__OSInitAudioSystem` `8009F5E8` rw, `__OSStopAudioSystem` `8009F7A4` rw, `__OSUnhandledException` `800A09FC` r, `fn_800A1A48` (interrupt mask setter) `800A1A48` rw, `__OSDispatchInterrupt` `800A1E30` r, `AIInitDMA` `800B1D54` rw, `AIStartDMA` `800B1DDC` rw, `AIStopDMA` `800B1DF4` rw, `AIGetDMAStartAddr` `800B1E0C` r, `fn_800B2328` (AI DMA handler) `800B2328` rw, `ARGetDMAStatus` `800B2654` r, `ARStartDMA` `800B2690` rw, `ARInit` `800B2864` rw, `fn_800B293C` (AR DMA handler) `800B293C` rw, `fn_800B29B4` (ARAM size probe) `800B29B4` rw, `DSPCheckMailToDSP` `800B4544` r, `DSPCheckMailFromDSP` `800B4554` r, `DSPReadMailFromDSP` `800B4564` r, `DSPSendMailToDSP` `800B457C` w, `DSPInit` `800B4590` rw, `__DSPHandler` `800B4754` rw |
| DI `0xCC006000` | 24 | `__OSGetDIConfig` `8009E38C` r, `__OSUnhandledException` `800A09FC` r, `__DVDInterruptHandler` `800A8658` rw, `Read` `800A8A2C` w, `DVDLowRead` `800A8BBC` w, `DVDLowSeek` `800A8E54` w, `DVDLowWaitCoverClose` `800A8EE8` w, `DVDLowReadDiskID` `800A8F14` w, `DVDLowStopMotor` `800A8FB8` w, `DVDLowRequestError` `800A9044` w, `DVDLowInquiry` `800A90D0` w, `DVDLowAudioStream` `800A916C` w, `DVDLowRequestAudioStatus` `800A9204` w, `DVDLowAudioBufferConfig` `800A9290` w, `DVDLowReset` `800A932C` w, `DVDLowClearCallback` `800A93FC` w, `DVDInit` `800A9D74` w, `cbForStateGettingError` `800AA11C` r, `cbForUnrecoveredErrorRetry` `800AA418` r, `cbForStateMotorStopped` `800AACF0` w, `stateBusy` `800AB004` rw, `fn_800AB324` (device check on resume) `800AB324` r, `DVDReset` `800ABD68` rw, `DVDCheckDisk` `800AC258` r |
| SI `0xCC006400` | 13 | `fn_800C6FA0` (transfer completion) `800C6FA0` rw, `SIInterruptHandler` `800C729C` rw, `fn_800C75E0` (polling interrupt enable) `800C75E0` rw, `SIInit` `800C7838` rw, `fn_800C78EC` (transfer start) `800C78EC` rw, `SIGetStatus` `800C7AF8` r, `SISetCommand` `800C7B74` w, `SITransferCommands` `800C7B88` w, `SISetXY` `800C7B98` w, `SIEnablePolling` `800C7C04` w, `SIDisablePolling` `800C7CA0` w, `SIGetResponseRaw` `800C7D0C` r, `SIGetResponse` `800C7DE0` r |
| EXI `0xCC006800` | 19 | `fn_800A1A48` (interrupt mask setter) `800A1A48` rw, `__OSDispatchInterrupt` `800A1E30` r, `EXIImm` `800C5088` w, `EXIDma` `800C5384` w, `EXISync` `800C5470` r, `EXIClearInterrupts` `800C56BC` rw, `__EXIProbe` `800C5780` rw, `EXISelect` `800C5BF0` rw, `EXIDeselect` `800C5D1C` rw, `EXIIntrruptHandler` `800C5E2C` rw, `TCIntrruptHandler` `800C5EF4` rw, `EXIInit` `800C61DC` rw, `DBWrite` `80106018` rw, `DBInitComm` `801063F4` w, `fn_801064E8` (debugger EXI2) `801064E8` rw, `fn_80106594` (debugger EXI2) `80106594` rw, `fn_80106670` (debugger EXI2) `80106670` rw, `fn_8010674C` (debugger EXI2) `8010674C` rw, `fn_801067F8` (debugger EXI2) `801067F8` rw |
| AI `0xCC006C00` | 15 | `fn_800A1A48` (interrupt mask setter) `800A1A48` rw, `__OSDispatchInterrupt` `800A1E30` r, `AISetStreamPlayState` `800B1E28` rw, `AIGetStreamPlayState` `800B1F00` r, `AISetDSPSampleRate` `800B1F10` rw, `AIGetDSPSampleRate` `800B1FF0` r, `fn_800B2004` (set stream sample rate) `800B2004` rw, `AIGetStreamSampleRate` `800B20D8` r, `AISetStreamVolLeft` `800B20E8` rw, `AIGetStreamVolLeft` `800B2104` r, `AISetStreamVolRight` `800B2114` rw, `AIGetStreamVolRight` `800B2130` r, `AIInit` `800B2140` rw, `fn_800B22AC` (AI stream handler) `800B22AC` rw, `fn_800B242C` (AI sample-rate sync loop) `800B242C` rw |
| Locked cache `0xE0000000` | 5 | `fn_8009F9F8` (locked-cache enable worker) `8009F9F8` c, `LCDisable` `8009FAFC` c, `fn_800C9B40` (THP frame decode) `800C9B40` w, `fn_800CB5C8` (THP frame decode) `800CB5C8` w, `fn_800CD054` (THP frame decode) `800CD054` w |

Notes:

- `DBWrite`, `DBInitComm`, `fn_8010646C`-`fn_801067F8` are the debugger's EXI channel 2 link. They are reached only through the debugger's function table.
- The THP decoder is the only user of locked-cache memory. It writes decoded rows there and copies them out with `LCStoreData` (`0x8009FB48`), which uses the DMA registers. `THPSimpleInit` turns the cache on. The disc has 94 THP files, so this path is live.
- MusyX and `msm` have no register access of their own. They go through the AI, AR and DSP functions.

### Write-gather pipe, SDK (89 functions)

`DEMOPuts` `800AEFE8`, `fn_800B50F8` `800B50F8`, `__GXInitRevisionBits` `800B5288`, `GXInit` `800B542C`, `__GXSetVCD` `800B6FB4`, `__GXSetVAT` `800B78EC`, `GXSetArray` `800B7C68`, `GXInvalidateVtxCache` `800B7CAC`, `GXSetTexCoordGen2` `800B7CBC`, `GXSetNumTexGens` `800B7F3C`, `GXFlush` `800B800C`, `GXSetDrawSync` `800B8208`, `GXSetDrawDone` `800B82BC`, `GXDrawDone` `800B83A0`, `GXPixModeSync` `800B8420`, `GXBegin` `800B87EC`, `__GXSendFlushPrim` `800B88BC`, `GXSetLineWidth` `800B8944`, `GXSetPointSize` `800B8984`, `GXEnableTexOffsets` `800B89C4`, `GXSetCoPlanar` `800B8A34`, `__GXSetGenMode` `800B8A68`, `GXSetDispCopyYScale` `800B90E0`, `GXSetCopyClear` `800B91AC`, `GXSetCopyFilter` `800B9224`, `GXCopyDisp` `800B9440`, `GXCopyTex` `800B95A8`, `GXClearBoundingBox` `800B9734`, `GXLoadLightObjImm` `800B9B14`, `GXSetChanAmbColor` `800B9B90`, `GXSetChanMatColor` `800B9C78`, `GXSetNumChans` `800B9D60`, `GXSetChanCtrl` `800B9D9C`, `GXLoadTexObjPreLoaded` `800BA4B4`, `GXLoadTlut` `800BA6BC`, `GXInvalidateTexAll` `800BA880`, `GXSetTexCoordScaleManually` `800BA8F0`, `fn_800BA96C` `800BA96C`, `__GXSetTmemConfig` `800BAB88`, `GXSetTevIndirect` `800BAEDC`, `GXSetIndTexMtx` `800BAF48`, `GXSetIndTexCoordScale` `800BB0C0`, `GXSetIndTexOrder` `800BB204`, `__GXSetIndirectMask` `800BB570`, `__GXFlushTextureState` `800BB5A0`, `GXSetTevOp` `800BB5C4`, `GXSetTevColorIn` `800BB650`, `GXSetTevAlphaIn` `800BB694`, `GXSetTevColorOp` `800BB6D8`, `GXSetTevAlphaOp` `800BB740`, `GXSetTevColor` `800BB7A8`, `GXSetTevColorS10` `800BB808`, `GXSetTevKColor` `800BB86C`, `GXSetTevKColorSel` `800BB8D0`, `GXSetTevKAlphaSel` `800BB92C`, `GXSetTevSwapMode` `800BB988`, `GXSetTevSwapModeTable` `800BB9D0`, `GXSetAlphaCompare` `800BBA50`, `GXSetZTexture` `800BBA94`, `GXSetTevOrder` `800BBB20`, `GXSetFog` `800BBCE4`, `GXSetFogRangeAdj` `800BBEF8`, `GXSetBlendMode` `800BC01C`, `GXSetColorUpdate` `800BC070`, `GXSetAlphaUpdate` `800BC09C`, `GXSetZMode` `800BC0C8`, `GXSetZCompLoc` `800BC0FC`, `GXSetPixelFmt` `800BC130`, `GXSetDither` `800BC204`, `GXSetDstAlpha` `800BC230`, `GXSetFieldMask` `800BC26C`, `GXSetFieldMode` `800BC2A4`, `GXDrawCylinder` `800BC31C`, `GXDrawSphere` `800BC9E8`, `GXCallDisplayList` `800BCEF4`, `GXSetProjection` `800BD0D8`, `GXSetProjectionv` `800BD17C`, `GXLoadPosMtxImm` `800BD250`, `GXLoadNrmMtxImm` `800BD2A0`, `GXLoadTexMtxImm` `800BD324`, `__GXSetViewport` `800BD3D8`, `GXSetScissor` `800BD52C`, `GXSetScissorBoxOffset` `800BD5A4`, `GXSetClipMode` `800BD5E4`, `__GXSetMatrixIndex` `800BD60C`, `GXSetGPMetric` `800BD690`, `GXClearPixMetric` `800BE4DC`, `GXSetVCacheMetric` `800BE50C`, `GXClearVCacheMetric` `800BE5E4`

### Write-gather pipe, game code in `main.dol` (43 functions, 1,093 stores)

- `game/printfunc.c`: `pfDrawFonts` `8000CAD4`, `WireDraw` `8000D9BC`
- `game/sprput.c`: `HuSprDisp` `800117BC`, `HuSpr3DDisp` `80013504`
- `game/hsfdraw.c`: `FaceDraw` `800191A8`, `FaceDrawShadow` `8001EACC`, `MDFaceDraw` `80021D7C`, `MakeCalcNBT` `80022B08`, `MakeNBT` `80022EB0`
- `game/hsfman.c`: `Hu3DShadowExec` `8002B848`, `Hu3DReflectModelExec` `8002C090`, `Hu3DZClear` `8002CC68`, `Hu3DBloomExec` `8002D3B4`
- `game/hsfanim.c`: `Hu3DParticleCreate` `8003413C`, `DrawQuad` `800381C4`, `DrawWave` `8003840C`
- `game/wipe.c`: `WipeNormalFade` `8004AC4C`, `WipeCrossFade` `8004AED4`, `WipeDissolve` `8004B2EC`, `WipeViewShift` `8004B828`, `WipeImage` `8004C2D4`, `WipeWave` `8004CCC0`, `WipeLoadDraw` `8004D614`
- `game/window.c`: `MesDispFunc` `8004EE9C`
- `game/THPDraw.c`: `THPGXYuv2RgbDraw` `8006C7BC`
- `board/scroll.c`: `MapViewPathDraw` `80177994`, `MapViewDraw` `80177F30`
- `board/masu.c`: `MasuDisplayListMake` `801790A8`, `MasuTrapEffDisplayListMake` `8017A378`
- `board/sai.c`: `SaiObjEffCreate` `80190E68`, `SaiObjEffTriDraw` `8019165C`
- `board/capevent.c`: `SnapShotModelDraw` `801DEAAC`
- `board/capsule.c`: `CapsuleCrackEffCreate` `801F0C98`
- `board/capmain.c`: `MBCapsuleStarEffCreate` `80205AAC`, `CapsuleEffCreate` `8020CB48`
- `board/effectold.c`: `FadeDraw` `80225D40`
- `board/effect.c`: `MBEffectCreate` `802268C4`
- `board/pauseconfig.c`: `PauseDispCopyDraw` `8022E6A0`
- `board/telop.c`: `KoopaTimeTelopDraw` `80234E88`
- `board/wipe.c`: `WipeGridDraw` `80238D94`, `WipePaperDraw` `802396AC`, `WipeCrackDraw` `8023A950`, `WipeImageDraw` `8023B674`

### Write-gather pipe, RELs (96 functions in 47 files, 2,010 stores)

All are stores: 1,477 floats, 324 bytes, 172 halfwords and 37 words. Numbers in brackets are stores per function.

| REL | Functions |
|---|---|
| `bdresultdll` | `fn_1_15218` (36), `fn_1_1A42C` (18) |
| `m701DLL` | `fn_1_9C44` (15), `fn_1_A4B0` (15), `fn_1_AFF0` (15) |
| `m702DLL` | `fn_1_9FA8` (20) |
| `m706Dll` | `fn_1_DB6C` (12), `fn_1_DFC4` (32), `fn_1_EF38` (28) |
| `m708DLL` | `fn_1_24B34` (16) |
| `m709DLL` | `fn_1_10668` (20) |
| `m711DLL` | `fn_1_2360` (14), `fn_1_5BB0` (21) |
| `m713dll` | `fn_1_D328` (20), `fn_1_D774` (36), `fn_1_ECC4` (9) |
| `m720DLL` | `fn_1_8494` (20), `fn_1_8D08` (20), `fn_1_9614` (20), `fn_1_D6C4` (20) |
| `m722DLL` | `fn_1_66CC` (8), `fn_1_7CF4` (36), `fn_1_8414` (36) |
| `m725DLL` | `fn_1_31020` (16) |
| `m726DLL` | `fn_1_10338` (20), `fn_1_4F7C` (20), `fn_1_A8C8` (15) |
| `m730DLL` | `fn_1_18E34` (4), `fn_1_19020` (6) |
| `m731DLL` | `fn_1_8274` (28) |
| `m732DLL` | `fn_1_684C` (20) |
| `m735DLL` | `fn_1_4684` (20) |
| `m737DLL` | `fn_1_2D714` (16) |
| `m739DLL` | `fn_1_1FC60` (4), `fn_1_1FE4C` (6) |
| `m742Dll` | `fn_1_F2DC` (12) |
| `m745DLL` | `fn_1_32FFC` (16) |
| `m748DLL` | `fn_1_85F0` (6), `fn_1_87A0` (24) |
| `m749DLL` | `fn_1_65B4` (6) |
| `m751DLL` | `fn_1_3278` (20), `fn_1_3B24` (20), `fn_1_4C80` (20) |
| `m752DLL` | `fn_1_11690` (20), `fn_1_11FBC` (20), `fn_1_12758` (20), `fn_1_12CC0` (12) |
| `m753DLL` | `fn_1_12E6C` (20), `fn_1_136E8` (20), `fn_1_13E64` (20), `fn_1_14EA8` (20) |
| `m756DLL` | `fn_1_35C8` (14), `fn_1_6998` (20) |
| `m761DLL` | `fn_1_35D4` (20), `fn_1_3DC0` (20), `fn_1_454C` (20), `fn_1_56E4` (20) |
| `m764dll` | `fn_1_38A8` (36) |
| `m769Dll` | `fn_1_CE38` (12) |
| `m772Dll` | `fn_1_E5A0` (12) |
| `m773Dll` | `fn_1_C8A4` (8) |
| `m774Dll` | `fn_1_D82C` (24) |
| `m776Dll` | `fn_1_3B9C` (9), `fn_1_3D98` (9), `fn_1_41EC` (99), `fn_1_8590` (18) |
| `m777DLL` | `fn_1_28C8` (24) |
| `m779DLL` | `fn_1_29188` (16), `fn_1_3520` (14), `fn_1_6890` (14), `fn_1_A854` (20) |
| `m780Dll` | `fn_1_60D4` (7), `fn_1_7274` (70) |
| `m783DLL` | `fn_1_BDC0` (10) |
| `m784DLL` | `fn_1_2180` (20), `fn_1_8AC` (40), `fn_1_A3C8` (20) |
| `mde3dll` | `fn_1_2224` (32) |
| `mdmic7dll` | `fn_1_1F13C` (28), `fn_1_6B7C` (20) |
| `mdmini7dll` | `fn_1_1E790` (28), `fn_1_7554` (20) |
| `mdparty7dll` | `fn_1_26F84` (28), `fn_1_7234` (20) |
| `mdsing7dll` | `fn_1_300F0` (28), `fn_1_8E30` (20) |
| `mgriverDll` | `fn_1_11D88` (12) |
| `safdll` | `fn_1_1724` (60), `fn_1_22E0` (80), `fn_1_2F7C` (20), `fn_1_352C` (20) |
| `w04Dll` | `fn_1_10BF0` (16), `fn_1_22748` (4) |
| `w05dll` | `fn_1_12074` (12), `fn_1_19FC` (8), `fn_1_FC18` (20) |

## 2. Is function-level replacement enough?

**Yes, with four things to handle.** No game function in `main.dol` and no REL function touches any register but the pipe. The remaining cases are:

1. **Direct pipe writes.** 139 game functions (43 in the DOL, 96 in RELs) write to the pipe with inline stores, so memory writes to `0xCC008000` must reach the GX decoder.
2. **Pipe redirection.** Between `GXBeginDisplayList` and `GXEndDisplayList` the same stores must land in guest RAM, in order and at once.
   - DOL callers: `MDFaceDraw`, `Hu3DParticleCreate`, `MasuDisplayListMake`, `MasuTrapEffDisplayListMake`, `SaiObjEffCreate`, `CapsuleCrackEffCreate`, `MBCapsuleStarEffCreate`, `CapsuleEffCreate`, `MBEffectCreate`.
   - REL callers: `w05dll` (3), `mdmic7dll`, `mdmini7dll`, `mdparty7dll`, `mdsing7dll` (2 each), `m722DLL`, `m730DLL`, `m739DLL` (1 each).
   - `w05dll` copies the finished list with `memcpy` (`fn_1_19FC`, `fn_1_FC18`, `fn_1_12074`), so the buffer contents must be real.
   - `GXEndDisplayList` reads the PI write pointer to get the list's size. Replace begin, end and the pipe together.
   - `MDFaceDraw` turns interrupts off around its list when the loading thread is active, so lists are also built outside the main thread.
3. **Pixels written by the CPU into the XFB.** `OSPanic` (`0x8003D78C`, a game override in `fault.c`) and `_HuDvdErrDispXFB`/`DvdErrDispXFB` (disc error screen) draw straight into the frame buffer in RAM. A renderer that shows only its own copy of the XFB won't display these.
4. **OS globals in low memory.** Game code reads values such as the bus clock at `0x800000F8` (seen in `HuMCPeriodicProc`). The native boot code must fill them in. I didn't list every such read.

## 3. EFB reads, readback, sync and metrics

| Item | Result |
|---|---|
| EFB space `0xC8000000` | No access anywhere |
| `GXPeek*`, `GXReadXfRasMetric`, `GXReadBoundingBox` | Not present |
| Bounding box | `GXClearBoundingBox` is called once, by `__GXInitGX`. The PE bounding box registers are never read |
| `GXPoke*` | Setup calls in `__GXInitGX` only. No pixel is ever poked |
| `GXCopyTex` | 15 DOL sites and 30 REL sites in 18 files. No sign of CPU readback (see below) |
| Draw sync | `GXSetDrawSync` is called only by `HuPerfBegin` and `HuPerfEnd`, with tokens `0xFF00` and `0xFF01`. The callback is `DSCallbackFunc` (`0x8003C148`), which runs a stopwatch |
| Draw done | `GXDrawDone`: `HuSysDoneRender`, `TeresaMatHook`, `m788dll` `fn_1_B200`. `GXSetDrawDone`/`GXWaitDrawDone`: `Hu3DExec`, every frame. `SnapShotModelDraw` also waits three times. No draw-done callback is ever set, apart from a clear to null in the GX reset hook |
| GP, vertex cache, memory and pixel metrics | Read only by `DSCallbackFunc` and `DEMOWriteStats`. Both sit behind flags (`0x802F2EC0` and `DemoStatEnable` `0x802F2CF0`) that no code sets, so they never run |

**Why I think there is no readback:** a CPU read of copied data needs `DCInvalidateRange` on the buffer first. Every caller of that function was checked. In the one REL that uses both calls (`m722DLL`), the invalidated buffer is a display list. `main.dol` has no such caller either. `SnapShotModelDraw` uses its copy as a texture only. The copy still has to stay reachable by its guest address, because it is loaded as a texture later.

## 4. Disc audio streaming

**Unused.**

- `HuAudStreamPauseOn` (`0x80042044`), `HuAudStreamPauseOff` (`0x80042068`) and `HuAudStreamVolSet` (`0x80042008`) are called only from `game/kerent.c`. That file is 2,701 one-instruction jump stubs (`0x8023CF6C`-`0x8023F99C`). No code, data or REL relocation refers to any of them.
- No `DVDPrepareStream` function exists. The DVD library only ever queues command codes 1 (read), 4 (read for boot), 5 (disk ID), 7 (cancel stream) and 14 (inquiry). Code 7 comes only from the OS code that boots another DOL.
- So `0xE1` can go out only for that cancel, and `0xE2` is never sent. The `0xE3` motor stop command is used in error and cover-open handling.
- **One exception:** `stateCheckID3` sends `0xE4` (audio buffer config) when the drive re-checks the disc after an error or disc change. The setting comes from byte 8 of `boot.bin`, which is 0, so it means "off".
- AI streaming registers are still set up by `AIInit`. `AISetStreamPlayState` is otherwise reached only from SDK code.
- Music streams are ordinary `DVDReadAsyncPrio` reads (`msmStream*`).

## 5. Special instructions

**RELs: none.** They contain no `mtspr`/`mfspr` except LR and CTR, and none of the instructions in the second table. All their paired-single loads and stores use GQR0.

| SPR (reads / writes in `main.dol`) | Functions, leaving out the debugger |
|---|---|
| HID2 (8 / 4) | `PPCMfhid2`, `PPCMthid2`, `__OSFPRInit`, `fn_8009F9F8`, `LCDisable`, `LCQueueWait`, `__OSLoadFPUContext`, `__OSSaveFPUContext` |
| WPAR (2 / 1) | `PPCMfwpar`, `PPCMtwpar`, called from `GXInit` and `GXResetWriteGatherPipe` |
| DMAU, DMAL (1 / 2 each) | `LCStoreBlocks` `0x8009FB24` |
| GQR0 (1 / 2) | `__OSPSInit` |
| GQR1, GQR7 (5 / 3 each) | `__OSPSInit`, context save and load, exception handlers |
| GQR2, GQR3, GQR4 (5 / 5 each) | As above, plus `HuSysInit` `0x8000AD94` (game code, inlined setup) and `THPInit` |
| GQR5 (6 / 7) | As GQR2, plus `fn_800C9A34` (THP) |
| GQR6 (6 / 5) | `__OSPSInit`, context save and load, exception handlers, `fn_800C9A34` |
| DEC (1 / 2) | `PPCMtdec`, used by the alarm code |
| MMCR0, MMCR1, PMC1-4 (1 / 2 each) | `PPCMtmmcr0`, `PPCMtmmcr1`, `PPCMtpmc1`-`4`, called from `OSInit` only |
| HID0 (7 / 8) | `PPCMfhid0`, `PPCMthid0`, `DCEnable`, `ICFlashInvalidate`, `ICEnable`, `Reset`, `fn_800A4BE8` |
| L2CR (2 / 2) | `PPCMfl2cr`, `PPCMtl2cr` |
| IBAT, DBAT | `Config24MB`, `Config48MB`, `fn_8009F9F8` (DBAT3) |
| SRR0, SRR1, SPRG0-3, DSISR, DAR, XER | Exception vectors, context switch and the debugger. `OSSwitchFPUContext` is also included |

The debugger's `TRKSaveExtended1Block` (`0x801055E0`) and `TRKRestoreExtended1Block` (`0x80105798`) touch nearly every SPR. They can be ignored.

GQR use outside GQR0 is small: 3 instructions with GQR2, 2 with GQR4, 148 with GQR5 and 288 with GQR6. GQR5 and GQR6 change at run time, so the THP code can't assume fixed scales.

| Instruction | Count | Where |
|---|---|---|
| `mfmsr` / `mtmsr` | 53 / 26 | 30 and 3 of these are in the debugger's exception vectors (`0x800037E4`-`0x80005514`). The rest: `OSDisableInterrupts`, `OSEnableInterrupts`, `OSRestoreInterrupts`, `OSSetCurrentContext`, context save and load, `__OSFPRInit`, `fn_8009F9F8`, `__init_hardware`, the BAT setup and the debugger |
| `sc` | 3 | `PPCSync`, `DCFlushRange`, `DCStoreRange`. The handler only synchronises, so treat it as a no-op |
| `rfi` | 35 | 24 in the debugger's vectors. The rest: `OSExceptionVector`, `OSLoadContext`, `OSSwitchFPUContext`, `Config24MB`, `Config48MB`, `RealMode`, `fn_800A4BE8` and the debugger |
| `mftb` | 8 | `OSGetTime` (3), `OSGetTick` (1), `Reset` (2), debugger (2) |
| `dcbz` | 13 | `DCZeroRange` (1), THP `fn_800CEB00`, `fn_800CF17C`, `fn_800CF824` (4 each). These must really clear memory |
| `dcbz_l` | 1 | `fn_8009F9F8` |
| `icbi` | 4 | `ICInvalidateRange`, `__flush_cache`, two in debugger code |
| `dcbf` / `dcbst` / `dcbi` | 3 / 5 / 3 | `DC*` functions, `__flush_cache`, `LCDisable`, `fn_8009F9F8`, debugger |
| `tlbie`, `lwarx`, `stwcx.`, `eciwx`, `ecowx` | 0 | Not used |

**The unknown words in the RELs** (handoff question 3) are `lvx` and `stvx`, which the GameCube CPU doesn't have. They are in the compiler's `_savevr` and `_restorevr` helpers, 24 words in each of 125 RELs. No call or relocation refers to them. The undecoded words in `main.dol` are zero padding and a debugger text string.

## 6. Microphone

The path has four layers, and only the last one touches hardware:

1. `game/mic.c` (`HuMC*`, `Mic*`, `MC*`). 16 RELs call `HuMCInit`.
2. The speech library: `gsapi_*` (`0x8010B0EC`-`0x8010CE20`), `asrspi_*`, and the sample feed `M2S*` and `Sid*`. The engine code appears to fill `0x801087F8` to about `0x80146000`. It is ordinary guest code with no hardware access.
3. Nintendo's MIC library: `MICInit` `0x80106AC8` to `MICIsAttached` `0x80107848`, plus helpers up to `0x801087F8`.
4. EXI: the helpers at `0x80108170`, `0x80108248`, `0x80108368` (`EXIImm`) and `0x80108450` (`EXIDma` for samples).

It uses EXI channel 1, which is memory card slot B. The mic's EXI callback is `fn_80107DBC`, and a periodic alarm set by `MICInit` runs `fn_8010805C`.

**The recogniser is ScanSoft's ASR 1600**, sold to GameCube developers as the VoCon Games Speech SDK. The disc evidence is the model names (`asr16v220_*.lng`, with the string `1600.2` inside the US English file) and the `gsapi_*` names. [Trade press](http://www.nintendoworldreport.com/news/10219/speech-recognition-sdk-available-for-gc) reports the SDK for GameCube, and press material of the time names the engine for Mario Party 6. I found no text in this disc that names the company.

**Recommendation:** replace the 20 or so `MIC*` functions with host audio capture and keep the recogniser as recompiled guest code.

## 7. Interrupts, callbacks and threads

### Interrupt handlers (`__OSSetInterruptHandler`, `0x800A19A4`)

| Interrupt | Handler | Set by |
|---|---|---|
| 0-4 memory | `MEMIntrruptHandler` | `__OSInitMemoryProtection` |
| 5 AI DMA | `fn_800B2328` | `AIInit` |
| 6 ARAM DMA | `fn_800B293C` | `ARInit` |
| 7 DSP | `__DSPHandler` | `DSPInit` |
| 8 AI stream | `fn_800B22AC` | `AIInit` |
| 9-16 EXI | `EXIIntrruptHandler` (9, 12, 15), `TCIntrruptHandler` (10, 13, 16), `EXTIntrruptHandler` (11, 14) | `EXIInit` |
| 17 CP | `fn_800B6364` | `__GXFifoInit` |
| 18, 19 PE token, finish | `fn_800B85AC`, `fn_800B8678` | `__GXPEInit` |
| 20 SI | `SIInterruptHandler` | `SIInit` |
| 21 DI | `__DVDInterruptHandler` | `DVDInit` |
| 22 reset button | `__OSResetSWInterruptHandler` | `OSInit` |
| 24 VI | `fn_800ACB9C` | `VIInit` |
| 25 debugger | `fn_8010646C` | `DBInitInterrupts` |

`__OSSetExceptionHandler` sets the default handler, the decrementer (8), FPU unavailable (7) and external interrupt (4).

### Callbacks

| Kind | Callback | Set by |
|---|---|---|
| VI pre-retrace | `HuDvdErrDispIntFunc` (wakes the error-display thread) | `HuDvdErrDispInit` |
| VI post-retrace | `PadReadVSync` | `HuPadInit` |
| AI DMA | `fn_800F1408` (MusyX), then `msmSysServer`, which keeps and calls the earlier one | `salInitAi`, `msmSysInit` |
| AI DMA during movies | `THPAudioMixCallback` | `THPSimpleInit` |
| ARAM DMA | `__ARQInterruptServiceRoutine` | `ARQInit` |
| ARAM queue | `ArqCallBack`, `ArqCallBackAM`, `ArqCallBackAMFileRead`, plus MusyX's own | `HuAR_*`, `aram*` |
| DSP task | `fn_800F1524`, `fn_800F14B0`, `fn_800F14C0` (MusyX); `fn_800C0804`, `fn_800C0874` (card unlock) | `salInitDsp`, `__CARDUnlock` |
| DVD read | `HuDataDirReadAsyncCallBack`, `HuDVDReadAsyncCallBack`, `ReadCallback`, `__THPSimpleDVDCallback`, `msmStreamDvdCallback`, `msmStreamDvdCallback2` | `game/dvd.c`, `game/data.c`, `THPSimple.c`, `msmstream.c` |
| Card write | `WriteCallBack` | `HuCardWriteAsync`, `HuCardWriteSleep` |
| GX draw sync | `DSCallbackFunc` | `HuPerfInit` |
| OS error | DMA error: `DMAErrorHandler`. `HuMCSysInit` clears handler 16 | `__OSCacheInit`, `HuMCSysInit` |

- **`PadReadVSync` does more than read pads.** It also runs `msmSysRegularProc` and `HuMCPeriodicProc`, so sound and mic timing depend on the post-retrace callback.
- **Memory cards use the DSP too.** `__CARDUnlock` runs its own DSP task. Replacing the `CARD*` functions removes it. If they stay, the DSP layer must support two kinds of task.

### Alarms

- Game: `HuMCPeriodicProc` sets a 5 ms alarm that runs `MicThreadWakeup`.
- SDK, `AlarmHandlerForTimeout` and `AlarmHandler`: DVD timeouts and retries.
- SDK, `fn_800BEBB0`: memory card timeouts.
- SDK, `fn_800C7EA4`: delayed SI transfers.
- SDK, `fn_8010805C`: the mic's periodic alarm, the only `OSSetPeriodicAlarm` call.

### Threads (`OSCreateThread`, `0x800A5390`)

| Thread | Entry | Priority | Stack | Created by |
|---|---|---|---|---|
| Main | `main` | 16 | default | `__OSThreadInit` |
| Disc error and reset | `ToeThreadFunc` `0x80072564` | 8 | `0x1000` | `HuDvdErrDispInit` |
| Mic | `MicThreadFunc` `0x8009C6A4` | 31, raised for 5 ms per frame | `0x4000` | `HuMCInit` |
| Background loading | `LoadProcExec` `0x80005B8C` | 31 (idle) | `0x8000` | `HuLoadProcStart`, called by `safdll` |
| Movie decoding | `THPDecodeFunc` `0x8006D488` | 31 (idle) | `0x2000` | `THPTestProc` |
| Minigame coroutine | for example `m701DLL` `fn_1_23544` | same as its creator | `0x8000` in `m701DLL` and `m784DLL` | 32 RELs |

- The loading and movie threads both use `OSSetIdleFunction`, so they run only when the main thread is waiting. They are real work, not an empty idle loop.
- The raised mic priority comes from `MicThreadPrio` (`0x802F31F4`). `HuMCInit` sets it to 0, the highest, and `m719Dll` sets it to 17.

**REL threads.** 32 minigames contain the same C++ thread wrapper: `m701`, `m702`, `m708`, `m709`, `m711`, `m716`, `m720`, `m722`, `m725`, `m726`, `m727`, `m730`, `m731`, `m732`, `m735`, `m737`, `m739`, `m741`, `m745`, `m748`, `m749`, `m751`, `m752`, `m753`, `m756`, `m761`, `m777`, `m779`, `m781`, `m782`, `m783` and `m784` (all `DLL`). It works as a coroutine: the caller resumes the thread and waits on a semaphore, then the thread signals it and suspends itself. In `m701DLL` the object holding it is built by a function called from `_prolog`, so the path is live. I read the code in `m701DLL`; the others match by SDK calls and layout.

The dispatcher model in B1 should handle this, because a thread is only guest state. It does mean that `OSCreateThread`, `OSResumeThread`, `OSSuspendThread`, `OSCancelThread` and the semaphore functions need correct scheduling from the start, and that a savestate can hold a suspended minigame thread.

## What the plan should change

1. **1b and B3:** disc streaming is confirmed unused from the code. `HuAudStreamPauseOn/Off` are never called.
2. **B1:** add the 32 REL threads and the two working threads that run at idle priority. Skipping the idle loop must not skip these.
3. **B2:** add pipe redirection to RAM and CPU-drawn XFB content to the renderer's requirements.
4. **B3:** card unlock is a second DSP user unless the `CARD*` functions are replaced first.
5. **Handoff question 3** is answered: unused AltiVec helpers.

## What remains uncertain

- This is static analysis only. Nothing was run.
- A hardware address read from unknown memory, such as a structure field passed between functions, wouldn't be followed. The cross-check in step 4 limits this: outside the SDK, no code builds a hardware address other than the pipe's.
- Some data words in the RELs happen to look like hardware addresses. They sit in image and table data, and none of the ones loaded from a fixed address is used as a pointer. I didn't trace every table lookup.
- Arguments that come from memory or from callers couldn't always be resolved, so thread stack sizes in the other 30 RELs weren't confirmed.
- The "no readback" result rests on cache behaviour, not on tracing every copied buffer. A run-time check that traps CPU reads of copied buffers would settle it.
- The decomp's names could be wrong in places. The roles in brackets are mine.
