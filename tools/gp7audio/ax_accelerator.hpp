// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The DSP's sample accelerator (ADPCM, PCM8 and PCM16 reads from audio RAM).
// Lifted from Dolphin's Core/DSP/DSPAccelerator.h and the HLEAccelerator in
// Core/HW/DSPHLE/UCodes/AXVoice.h. Changes: the sample format is a plain u16 with
// accessors instead of a BitField union, logging and savestate code are left out,
// and audio RAM is an Aram view instead of the emulator's DSP manager.
#pragma once

#include "ax_common.hpp"
#include "ax_structs.hpp"

namespace gp7audio {

class Accelerator {
public:
  virtual ~Accelerator() = default;

  u16 ReadSample(const s16 *coefs);
  u16 ReadRaw();
  void WriteRaw(u16 value);

  u32 GetStartAddress() const { return m_start_address; }
  u32 GetEndAddress() const { return m_end_address; }
  u32 GetCurrentAddress() const { return m_current_address; }
  u16 GetSampleFormat() const { return m_sample_format; }
  s16 GetGain() const { return m_gain; }
  s16 GetYn1() const { return m_yn1; }
  s16 GetYn2() const { return m_yn2; }
  u16 GetPredScale() const { return m_pred_scale; }
  u16 GetInput() const { return m_input; }
  bool GetReadsStopped() const { return m_reads_stopped; }
  void SetStartAddress(u32 address);
  void SetEndAddress(u32 address);
  void SetCurrentAddress(u32 address);
  void SetSampleFormat(u16 format);
  void SetGain(s16 gain);
  void SetYn1(s16 yn1);
  void SetYn2(s16 yn2);
  void SetPredScale(u16 pred_scale);
  void SetInput(u16 input);
  void SetReadsStopped(bool stopped) { m_reads_stopped = stopped; }

protected:
  virtual void OnRawReadEndException() = 0;
  virtual void OnRawWriteEndException() = 0;
  virtual void OnSampleReadEndException() = 0;
  virtual u8 ReadMemory(u32 address) = 0;
  virtual void WriteMemory(u32 address, u8 value) = 0;
  u16 GetCurrentSample();

  // Fields of the sample format register.
  enum FormatSize : u16 { Size4Bit = 0, Size8Bit = 1, Size16Bit = 2, SizeInvalid = 3 };
  enum FormatDecode : u16 { ADPCM = 0, MMIOPCMNoInc = 1, PCM = 2, MMIOPCMInc = 3 };
  enum FormatGainScale : u16 {
    GainScale2048 = 0,
    GainScale1 = 1,
    GainScale65536 = 2,
    GainScaleInvalid = 3
  };
  u16 FormatSizeBits() const { return m_sample_format & 3; }
  u16 FormatDecodeBits() const { return (m_sample_format >> 2) & 3; }
  u16 FormatGainScaleBits() const { return (m_sample_format >> 4) & 3; }

  u32 m_start_address = 0;
  u32 m_end_address = 0;
  u32 m_current_address = 0;
  u16 m_sample_format = 0;
  s16 m_gain = 0;
  s16 m_yn1 = 0;
  s16 m_yn2 = 0;
  u16 m_pred_scale = 0;
  u16 m_input = 0;
  // After an end-of-sample exception the accelerator returns zeros until YN2 is written.
  bool m_reads_stopped = false;
};

// The accelerator as the AX program uses it: end-of-sample handling looks at the
// voice's parameter block.
class HLEAccelerator final : public Accelerator {
public:
  explicit HLEAccelerator(Aram *aram) : m_aram(aram) {}
  AXPB *acc_pb = nullptr;

protected:
  void OnRawReadEndException() override {}
  void OnRawWriteEndException() override {}
  void OnSampleReadEndException() override;
  u8 ReadMemory(u32 address) override { return m_aram->Read(address); }
  void WriteMemory(u32 address, u8 value) override { m_aram->Write(address, value); }

private:
  Aram *m_aram;
};

} // namespace gp7audio
