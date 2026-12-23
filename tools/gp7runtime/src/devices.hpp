// The console's hardware registers that the native host models itself: PI, VI,
// and small stand-ins for MI, DI, SI, EXI, AI and the DSP interface. Audio
// (tools/gp7audio) and graphics (tools/gp7video) replace the stand-ins by mapping
// their own windows over them.
#pragma once

#include <memory>
#include <string>

#include "core.hpp"
#include "gp7runtime/state_io.hpp"

namespace gp7 {

struct Devices;
// Maps all windows into `core`; the result owns them.
std::shared_ptr<Devices> InstallDevices(Core &core, VideoPort &video);

// For the audio part (audio_gp7.cpp): raises a DSP-interface interrupt bit of
// DSP control (0x08 AI DMA, 0x20 ARAM DMA, 0x80 DSP), and the 16 MB of audio RAM.
void DspRaise(Devices &devices, u16 bit);
u8 *DspAram(Devices &devices);
// For the audio part's native init functions (AIInit, ARInit, DSPInit,
// __OSInitAudioSystem, __OSStopAudioSystem): the register state they leave,
// without the side effects of a guest access (no DSP start stand-in, no mail).
// DSP control = (control & ~clear) | set; the interrupt is re-evaluated.
void DspSetControl(Devices &devices, u16 clear, u16 set);
void DspSetAramConfig(Devices &devices, u16 value);
// AI control = `control`; sample counter, volume and interrupt timing 0.
void AiReset(Devices &devices, u32 control);
void AiSetInterruptMask(Devices &devices, bool enabled);

// Active VI field duration (8,108,100 cycles for NTSC/PAL60; 9,720,000 for PAL 50 Hz).
u64 ViFieldCycles(const Devices &devices);
double ViFieldSeconds(const Devices &devices);

// Big-endian access to a byte array of registers, for the simple windows.
u64 LoadBig(const u8 *p, u32 size);
void StoreBig(u8 *p, u64 value, u32 size);

// Save/validate/load all device registers (except ARAM, which is its own 16 MB section).
void SaveDevicesState(const Devices &devices, StateWriter &out);
bool ValidateDevicesState(const u8 *data, std::size_t size, std::string *error);
bool LoadDevicesState(Devices &devices, const u8 *data, std::size_t size, std::string *error);
u32 DspAramSize(const Devices &devices);

} // namespace gp7
