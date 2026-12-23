// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The DSP as Mario Party 7 uses it: the boot ROM's loader and the AX program
// (CRC 0x3AD3B7AC), as a standalone mixer. Lifted from Dolphin's
// Core/HW/DSPHLE/UCodes/AX.{h,cpp}, ROM.cpp and MailHandler.cpp. Changes: no
// ucode interface or switching (another program is an error), guest memory and
// audio RAM are views, interrupts go through a callback, no savestate code.
#pragma once

#include <array>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ax_accelerator.hpp"
#include "ax_common.hpp"
#include "ax_mix_control.hpp"
#include "ax_structs.hpp"

namespace gp7audio {

// Mail from the DSP to the CPU (Dolphin's CMailHandler).
class Mailbox {
public:
  // Asks the host to raise the DSP interrupt `cycles` CPU cycles from now.
  using Raise = void (*)(void *user, int cycles);
  void SetRaise(Raise raise, void *user) {
    m_raise = raise;
    m_user = user;
  }
  void Push(u32 mail, bool interrupt, int cycles_into_future = 0);
  // What DSPCheckMailFromDSP sees: the top bit of the high half.
  bool HasMail() const { return ((m_pending.empty() ? m_last : m_pending.front().first) >> 31) != 0; }
  // DSPReadMailFromDSP: the high half, then the low half, which takes the mail.
  u32 Read();
  // What the emulator does when it switches DSP programs.
  void ClearPending() { m_pending.clear(); }
  void Clear() {
    m_pending.clear();
    m_last = 0;
  }
  std::size_t Pending() const { return m_pending.size(); }
  const std::deque<std::pair<u32, bool>> &Queue() const { return m_pending; }
  u32 Last() const { return m_last; }
  void Restore(std::deque<std::pair<u32, bool>> pending, u32 last) {
    m_pending = std::move(pending);
    m_last = last;
  }

private:
  std::deque<std::pair<u32, bool>> m_pending;
  u32 m_last = 0;
  Raise m_raise = nullptr;
  void *m_user = nullptr;
};

class AxMixer {
public:
  static constexpr u32 kAxCrc = 0x3AD3B7AC;

  AxMixer(GuestMemory *memory, Aram *aram);

  // Polyphase resampling coefficients (2 KB, as Dolphin's dsp_coef.bin). The
  // first file that exists with the right size is used. Without one, polyphase
  // voices are resampled linearly, as in Dolphin.
  bool LoadCoefficients(const std::vector<std::string> &paths);
  bool HasCoefficients() const { return m_coeffs_valid; }

  // The DSP after a reset: the boot ROM, which has sent its "ready" mail.
  void Reset();
  // A mail from the CPU (DSPSendMailToDSP). A command list is mixed at once.
  void HandleMail(u32 mail);

  Mailbox &Out() { return m_out; }
  void SetMemory(GuestMemory *memory) { m_memory = memory; }

  void SaveState(std::vector<u8> &out) const;
  static bool ValidateState(const u8 *data, std::size_t size);
  bool LoadState(const u8 *data, std::size_t size);

  struct Stats {
    u64 command_lists = 0;
    u64 unknown_mails = 0;
    u32 last_crc = 0;
    bool wrong_program = false;
  };
  const Stats &GetStats() const { return m_stats; }

private:
  // AX command and mail values.
  static constexpr u32 MAIL_CMDLIST = 0xBABE0000;
  static constexpr u32 MAIL_CMDLIST_MASK = 0xFFFF0000;
  static constexpr u32 TASK_MAIL_MASK = 0xFFFF0000;
  static constexpr u32 TASK_MAIL_TO_CPU = 0xDCD10000;
  static constexpr u32 DSP_INIT = TASK_MAIL_TO_CPU | 0x0000;
  static constexpr u32 DSP_RESUME = TASK_MAIL_TO_CPU | 0x0001;
  static constexpr u32 DSP_YIELD = TASK_MAIL_TO_CPU | 0x0002;
  static constexpr u32 TASK_MAIL_TO_DSP = 0xCDD10000;
  static constexpr u32 MAIL_RESUME = TASK_MAIL_TO_DSP | 0x0000;
  static constexpr u32 MAIL_NEW_UCODE = TASK_MAIL_TO_DSP | 0x0001;
  static constexpr u32 MAIL_RESET = TASK_MAIL_TO_DSP | 0x0002;
  static constexpr u32 MAIL_CONTINUE = TASK_MAIL_TO_DSP | 0x0003;

  enum class Program { Rom, Ax, Stopped };
  enum class MailState { WaitingForCmdListSize, WaitingForCmdListAddress, WaitingForNextTask };

  void RomHandleMail(u32 mail);
  void BootUCode();
  void AxInitialize();
  void AxHandleMail(u32 mail);

  // AXUCode, GameCube parts.
  void CopyCmdList(u32 addr, u16 size);
  AXMixControl ConvertMixerControl(u32 mixer_control);
  void HandleCommandList();
  void SignalWorkEnd();
  struct BufferDesc {
    int *ptr;
    int samples_per_milli;
  };
  template <int Millis, size_t BufCount>
  void InitMixingBuffers(u32 init_addr, const std::array<BufferDesc, BufCount> &buffers);
  void SetupProcessing(u32 init_addr);
  void DownloadAndMixWithVolume(u32 addr, u16 vol_main, u16 vol_auxa, u16 vol_auxb);
  void ReadPB(u32 addr, AXPB &pb);
  void WritePB(u32 addr, const AXPB &pb);
  void ProcessPBList(u32 pb_addr);
  void MixAUXSamples(int aux_id, u32 write_addr, u32 read_addr);
  void UploadLRS(u32 dst_addr);
  void SetMainLR(u32 src_addr);
  void RunCompressor(u16 threshold, u16 release_stages, u32 table_addr, u32 millis);
  void OutputSamples(u32 out_addr, u32 surround_addr);
  void MixAUXBLR(u32 ul_addr, u32 dl_addr);
  void SetOppositeLR(u32 src_addr);
  void SendAUXAndMix(u32 main_auxa_up, u32 auxb_s_up, u32 main_l_dl, u32 main_r_dl, u32 auxb_l_dl,
                     u32 auxb_r_dl);

  GuestMemory *m_memory;
  Aram *m_aram;
  Mailbox m_out;
  Stats m_stats;
  Program m_program = Program::Rom;

  // The boot ROM's loader (ROMUCode).
  u32 m_next_parameter = 0;
  u32 m_ucode_ram_address = 0;
  u32 m_ucode_length = 0;

  // AXUCode state. 32 samples per millisecond, for max 5 milliseconds.
  int m_samples_main_left[32 * 5]{};
  int m_samples_main_right[32 * 5]{};
  int m_samples_main_surround[32 * 5]{};
  int m_samples_auxA_left[32 * 5]{};
  int m_samples_auxA_right[32 * 5]{};
  int m_samples_auxA_surround[32 * 5]{};
  int m_samples_auxB_left[32 * 5]{};
  int m_samples_auxB_right[32 * 5]{};
  int m_samples_auxB_surround[32 * 5]{};

  u16 m_cmdlist[512]{};
  u32 m_cmdlist_size = 0;
  bool m_coeffs_valid = false;
  std::array<s16, 0x800> m_coeffs{};
  u16 m_compressor_pos = 0;
  std::unique_ptr<HLEAccelerator> m_accelerator;
  MailState m_mail_state = MailState::WaitingForCmdListSize;
};

} // namespace gp7audio
