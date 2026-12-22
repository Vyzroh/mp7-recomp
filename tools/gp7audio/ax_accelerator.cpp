// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Lifted from Dolphin's Core/DSP/DSPAccelerator.cpp; see ax_accelerator.hpp.
#include "ax_accelerator.hpp"

#include <algorithm>

namespace gp7audio {

u16 Accelerator::GetCurrentSample() {
  u16 val = 0;
  // The lower two bits of the sample format indicate the access size
  switch (FormatSizeBits()) {
  case Size4Bit:
    val = ReadMemory(m_current_address >> 1);
    if (m_current_address & 1)
      val &= 0xf;
    else
      val >>= 4;
    break;
  case Size8Bit:
    val = ReadMemory(m_current_address);
    break;
  case Size16Bit:
    val = (ReadMemory(m_current_address * 2) << 8) | ReadMemory(m_current_address * 2 + 1);
    break;
  default:  // produces garbage, but affects the current address
    break;
  }
  return val;
}

u16 Accelerator::ReadRaw() {
  u16 val = GetCurrentSample();
  if (FormatSizeBits() != SizeInvalid)
    m_current_address++;
  else
    m_current_address = (m_current_address & ~3) | ((m_current_address + 1) & 3);

  // Only reset things if we just read the end address (see the original for the
  // edge cases that are not handled).
  if (m_current_address - 1 == m_end_address) {
    m_current_address = m_start_address;
    OnRawReadEndException();
  }

  SetCurrentAddress(m_current_address);
  return val;
}

void Accelerator::WriteRaw(u16 value) {
  // Writes only seem to be accepted when the upper most bit of the address is set
  if (m_current_address & 0x80000000) {
    WriteMemory(m_current_address * 2, value >> 8);
    WriteMemory(m_current_address * 2 + 1, value & 0xFF);
    m_current_address++;
    OnRawWriteEndException();
  }
}

u16 Accelerator::ReadSample(const s16 *coefs) {
  if (m_reads_stopped)
    return 0x0000;

  u16 val = 0;
  u8 step_size = 0;
  s16 raw_sample;
  const u16 decode = FormatDecodeBits();
  if (decode == MMIOPCMNoInc || decode == MMIOPCMInc) {
    // The addresses can be complete nonsense in either of these modes
    raw_sample = m_input;
  } else {
    raw_sample = GetCurrentSample();
  }

  int coef_idx = (m_pred_scale >> 4) & 0x7;

  s32 coef1 = coefs[coef_idx * 2 + 0];
  s32 coef2 = coefs[coef_idx * 2 + 1];

  switch (decode) {
  case ADPCM: {
    // ADPCM really only supports 4-bit decoding, but for larger values on hardware, it just ignores
    // the upper 12 bits
    raw_sample &= 0xF;
    int scale = 1 << (m_pred_scale & 0xF);

    if (raw_sample >= 8)
      raw_sample -= 16;

    s32 val32 = (scale * raw_sample) + ((0x400 + coef1 * m_yn1 + coef2 * m_yn2) >> 11);
    val = static_cast<s16>(std::clamp<s32>(val32, -0x7FFF, 0x7FFF));
    step_size = 2;

    m_yn2 = m_yn1;
    m_yn1 = val;
    m_current_address += 1;

    // These two cases are handled in a special way, separate from normal overflow handling:
    // the ACCOV exception does not fire at all, the predscale register is not updated,
    // and if the end address is 16-byte aligned, the DSP loops to start_address + 1
    // instead of start_address.
    if ((m_end_address & 0xf) == 0x0 && m_current_address == m_end_address) {
      m_current_address = m_start_address + 1;
    } else if ((m_end_address & 0xf) == 0x1 && m_current_address == m_end_address - 1) {
      m_current_address = m_start_address;
    }
    // If any of these special cases were hit, the DSP does not update the predscale register.
    else if ((m_current_address & 15) == 0) {
      m_pred_scale = ReadMemory((m_current_address & ~15) >> 1);
      m_current_address += 2;
      step_size += 2;
    }
    break;
  }
  case MMIOPCMNoInc:
  case PCM:
  case MMIOPCMInc: {
    // Gain seems to only apply for PCM decoding
    u8 gain_shift = 0;
    switch (FormatGainScaleBits()) {
    case GainScale2048:
      gain_shift = 11;
      break;
    case GainScale1:
      gain_shift = 0;
      break;
    case GainScale65536:
      gain_shift = 16;
      break;
    default:
      break;
    }
    s32 val32 = ((static_cast<s32>(m_gain) * raw_sample) >> gain_shift) +
                (((coef1 * m_yn1) >> gain_shift) + ((coef2 * m_yn2) >> gain_shift));
    val = static_cast<s16>(val32);
    m_yn2 = m_yn1;
    m_yn1 = val;
    step_size = 2;
    if (decode != MMIOPCMNoInc)
      m_current_address += 1;
    break;
  }
  }

  // Check for loop.
  // YN1 and YN2 need to be initialized with their "loop" values,
  // which is usually done upon this exception.
  if (m_current_address == (m_end_address + step_size - 1)) {
    // Set address back to start address.
    m_current_address = m_start_address;
    m_reads_stopped = true;
    OnSampleReadEndException();
  }

  SetCurrentAddress(m_current_address);
  return val;
}

constexpr u32 START_END_ADDRESS_MASK = 0x3fffffff;
constexpr u32 CURRENT_ADDRESS_MASK = 0xbfffffff;

void Accelerator::SetStartAddress(u32 address) { m_start_address = address & START_END_ADDRESS_MASK; }
void Accelerator::SetEndAddress(u32 address) { m_end_address = address & START_END_ADDRESS_MASK; }
void Accelerator::SetCurrentAddress(u32 address) { m_current_address = address & CURRENT_ADDRESS_MASK; }
void Accelerator::SetSampleFormat(u16 format) { m_sample_format = format; }
void Accelerator::SetGain(s16 gain) { m_gain = gain; }
void Accelerator::SetYn1(s16 yn1) { m_yn1 = yn1; }
void Accelerator::SetYn2(s16 yn2) {
  m_yn2 = yn2;
  m_reads_stopped = false;
}
void Accelerator::SetPredScale(u16 pred_scale) { m_pred_scale = pred_scale & 0x7f; }
void Accelerator::SetInput(u16 input) { m_input = input; }

void HLEAccelerator::OnSampleReadEndException() {
  if (acc_pb->audio_addr.looping) {
    // Set the ADPCM info to continue processing at loop_addr.
    SetPredScale(acc_pb->adpcm_loop_info.pred_scale);
    if (acc_pb->is_stream != 1) {
      SetYn1(acc_pb->adpcm_loop_info.yn1);
      SetYn2(acc_pb->adpcm_loop_info.yn2);
    } else {
      // Refresh YN1 and YN2. This indirectly causes the accelerator to resume reads.
      SetYn1(GetYn1());
      SetYn2(GetYn2());
      // If we're streaming, increment the loop counter.
      acc_pb->loop_counter++;
    }
  } else {
    // Non looping voice reached the end -> running = 0.
    acc_pb->running = 0;
  }
}

} // namespace gp7audio
