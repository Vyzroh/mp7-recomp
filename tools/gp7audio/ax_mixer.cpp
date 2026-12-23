// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Lifted from Dolphin's Core/HW/DSPHLE/UCodes/AX.cpp (GameCube parts), ROM.cpp and
// MailHandler.cpp; see ax_mixer.hpp for what changed. The command list code below
// HandleCommandList is the original apart from the memory accessors.
#include "ax_mixer.hpp"

#include <cstdlib>
#include <initializer_list>
#include <cstring>
#include <fstream>
#include <iterator>

#include "ax_voice.hpp"

namespace gp7audio {
namespace {

enum CmdType {
  CMD_SETUP = 0x00,
  CMD_DL_AND_VOL_MIX = 0x01,
  CMD_PB_ADDR = 0x02,
  CMD_PROCESS = 0x03,
  CMD_MIX_AUXA = 0x04,
  CMD_MIX_AUXB = 0x05,
  CMD_UPLOAD_LRS = 0x06,
  CMD_SET_LR = 0x07,
  CMD_UNK_08 = 0x08,
  CMD_MIX_AUXB_NOWRITE = 0x09,
  CMD_UNK_0A = 0x0A,
  CMD_UNK_0B = 0x0B,
  CMD_UNK_0C = 0x0C,
  CMD_MORE = 0x0D,
  CMD_OUTPUT = 0x0E,
  CMD_END = 0x0F,
  CMD_MIX_AUXB_LR = 0x10,
  CMD_SET_OPPOSITE_LR = 0x11,
  CMD_COMPRESSOR = 0x12,
  CMD_SEND_AUX_AND_MIX = 0x13,
};

// Big-endian words read one at a time, where the original walks a pointer into
// guest memory.
class BeWords {
public:
  BeWords(GuestMemory &memory, u32 address) : m_memory(memory), m_address(address) {}
  s32 Next() {
    const s32 value = m_memory.ReadS32(m_address);
    m_address += 4;
    return value;
  }

private:
  GuestMemory &m_memory;
  u32 m_address;
};
class BeHalves {
public:
  BeHalves(GuestMemory &memory, u32 address) : m_memory(memory), m_address(address) {}
  u16 Next() {
    const u16 value = m_memory.ReadU16(m_address);
    m_address += 2;
    return value;
  }

private:
  GuestMemory &m_memory;
  u32 m_address;
};

// The empty-command-list time Dolphin uses for the end-of-frame mail.
constexpr int AX_EMPTY_COMMAND_LIST_CYCLES = 2500;

} // namespace

void Mailbox::Push(u32 mail, bool interrupt, int cycles_into_future) {
  if (interrupt) {
    if (m_pending.empty()) {
      if (m_raise)
        m_raise(m_user, cycles_into_future);
    } else {
      m_pending.front().second = true;
    }
  }
  m_pending.emplace_back(mail, false);
}

u32 Mailbox::Read() {
  if (!m_pending.empty()) {
    m_last = m_pending.front().first;
    const bool generate_interrupt = m_pending.front().second;
    m_pending.pop_front();
    if (generate_interrupt && m_raise)
      m_raise(m_user, 0);
  }
  const u32 mail = m_last;
  // The top bit reads as clear once the low half was read.
  m_last &= ~0x80000000u;
  return mail;
}

AxMixer::AxMixer(GuestMemory *memory, Aram *aram)
    : m_memory(memory), m_aram(aram), m_accelerator(std::make_unique<HLEAccelerator>(aram)) {}

bool AxMixer::LoadCoefficients(const std::vector<std::string> &paths) {
  constexpr std::size_t raw_coeffs_size = 0x800 * 2;
  m_coeffs_valid = false;
  for (const std::string &path : paths) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
      continue;
    std::vector<char> raw((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (raw.size() != raw_coeffs_size)
      continue;
    std::memcpy(m_coeffs.data(), raw.data(), raw_coeffs_size);
    for (auto &coef : m_coeffs)
      coef = static_cast<s16>(Swap16(static_cast<u16>(coef)));
    m_coeffs_valid = true;
    return true;
  }
  return false;
}

void AxMixer::Reset() {
  m_out.ClearPending();
  m_program = Program::Rom;
  m_next_parameter = 0;
  m_mail_state = MailState::WaitingForCmdListSize;
  m_cmdlist_size = 0;
  m_compressor_pos = 0;
  // ROMUCode::Initialize
  m_out.Push(0x8071FEED, false);
}

void AxMixer::HandleMail(u32 mail) {
  switch (m_program) {
  case Program::Rom:
    RomHandleMail(mail);
    break;
  case Program::Ax:
    AxHandleMail(mail);
    break;
  case Program::Stopped:
    ++m_stats.unknown_mails;
    break;
  }
}

void AxMixer::RomHandleMail(u32 mail) {
  if (m_next_parameter == 0) {
    // wait for beginning of UCode
    if ((mail & 0xFFFF0000) != 0x80F30000)
      m_out.Push(0xFEEE0000 | (mail & 0xFFFF), false);
    else
      m_next_parameter = mail;
    return;
  }
  switch (m_next_parameter) {
  case 0x80F3A001:
    m_ucode_ram_address = mail;
    break;
  case 0x80F3A002:
    m_ucode_length = mail & 0xffff;
    break;
  case 0x80F3D001:
    m_next_parameter = 0;
    BootUCode();
    return;
  default:  // 0x80F3B002 (data length) and 0x80F3C002 (IRAM address) don't matter here
    break;
  }
  m_next_parameter = 0;
}

void AxMixer::BootUCode() {
  const u8 *code = m_memory->ReadRange(m_ucode_ram_address, m_ucode_length);
  const u32 crc = code ? HashEctor(code, m_ucode_length) : 0;
  m_stats.last_crc = crc;
  if (crc != kAxCrc) {
    // Only Mario Party 7's AX program is supported (the memory card's unlock
    // program never gets here: the card is replaced at the library level).
    m_stats.wrong_program = true;
    m_program = Program::Stopped;
    return;
  }
  m_program = Program::Ax;
  m_out.ClearPending();
  AxInitialize();
}

void AxMixer::AxInitialize() {
  // A fresh AXUCode in the emulator: empty buffers and accelerator.
  for (int *buffer : {m_samples_main_left, m_samples_main_right, m_samples_main_surround,
                      m_samples_auxA_left, m_samples_auxA_right, m_samples_auxA_surround,
                      m_samples_auxB_left, m_samples_auxB_right, m_samples_auxB_surround})
    std::memset(buffer, 0, sizeof(m_samples_main_left));
  std::memset(m_cmdlist, 0, sizeof(m_cmdlist));
  m_cmdlist_size = 0;
  m_compressor_pos = 0;
  m_accelerator = std::make_unique<HLEAccelerator>(m_aram);
  m_mail_state = MailState::WaitingForCmdListSize;
  m_out.Push(DSP_INIT, true);
}

void AxMixer::SignalWorkEnd() {
  m_out.Push(DSP_YIELD, true, AX_EMPTY_COMMAND_LIST_CYCLES);
}

void AxMixer::AxHandleMail(u32 mail) {
  switch (m_mail_state) {
  case MailState::WaitingForCmdListSize:
    if ((mail & MAIL_CMDLIST_MASK) == MAIL_CMDLIST) {
      // A command list address is going to be sent next.
      m_cmdlist_size = static_cast<u16>(mail & ~MAIL_CMDLIST_MASK);
      m_mail_state = MailState::WaitingForCmdListAddress;
    } else {
      ++m_stats.unknown_mails;
    }
    break;

  case MailState::WaitingForCmdListAddress:
    CopyCmdList(mail, m_cmdlist_size);
    HandleCommandList();
    ++m_stats.command_lists;
    m_cmdlist_size = 0;
    SignalWorkEnd();
    m_mail_state = MailState::WaitingForNextTask;
    break;

  case MailState::WaitingForNextTask:
    if ((mail & TASK_MAIL_MASK) != TASK_MAIL_TO_DSP) {
      // The actual program does not check for the CDD1 prefix.
      mail = TASK_MAIL_TO_DSP | (mail & ~TASK_MAIL_MASK);
    }
    switch (mail) {
    case MAIL_RESUME:
      m_out.Push(DSP_RESUME, true);
      m_mail_state = MailState::WaitingForCmdListSize;
      break;
    case MAIL_NEW_UCODE:
      // Another DSP program; not used by this game with the card replaced.
      m_stats.wrong_program = true;
      m_program = Program::Stopped;
      break;
    case MAIL_RESET:
      Reset();
      break;
    case MAIL_CONTINUE:
      // The CPU does not wait for an answer and sends a command list next.
      m_mail_state = MailState::WaitingForCmdListSize;
      break;
    default:
      ++m_stats.unknown_mails;
      break;
    }
    break;
  }
}

void AxMixer::CopyCmdList(u32 addr, u16 size) {
  if (size >= std::size(m_cmdlist))
    return;
  m_memory->CopyFromEmuSwapped(m_cmdlist, addr, size * sizeof(u16));
}

template <int Millis, size_t BufCount>
void AxMixer::InitMixingBuffers(u32 init_addr, const std::array<BufferDesc, BufCount> &buffers) {
  std::array<u16, 3 * BufCount> init_array;
  m_memory->CopyFromEmuSwapped(init_array.data(), init_addr, sizeof(init_array));
  for (size_t i = 0; i < BufCount; ++i) {
    const BufferDesc &buf = buffers[i];
    s32 value = s32((u32(init_array[3 * i]) << 16) | init_array[3 * i + 1]);
    s16 delta = init_array[3 * i + 2];
    if (value == 0) {
      memset(buf.ptr, 0, Millis * buf.samples_per_milli * sizeof(int));
    } else {
      for (int j = 0; j < Millis * buf.samples_per_milli; ++j)
        buf.ptr[j] = value + j * delta;
    }
  }
}

void AxMixer::HandleCommandList()
{
  // Temp variables for addresses computation
  u16 addr_hi, addr_lo;
  u16 addr2_hi, addr2_lo;
  u16 size;

  u32 pb_addr = 0;

  u32 curr_idx = 0;
  bool end = false;
  // The bound is not in the original, which reads past the list.
  while (!end && curr_idx < std::size(m_cmdlist))
  {
    u16 cmd = m_cmdlist[curr_idx++];

    switch (cmd)
    {
      // Some of these commands are unknown, or unused in this AX HLE.
      // We still need to skip their arguments using "curr_idx += N".

    case CMD_SETUP:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      SetupProcessing(HILO_TO_32(addr));
      break;

    case CMD_DL_AND_VOL_MIX:
    {
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      u16 vol_main = m_cmdlist[curr_idx++];
      u16 vol_auxa = m_cmdlist[curr_idx++];
      u16 vol_auxb = m_cmdlist[curr_idx++];
      DownloadAndMixWithVolume(HILO_TO_32(addr), vol_main, vol_auxa, vol_auxb);
      break;
    }

    case CMD_PB_ADDR:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      pb_addr = HILO_TO_32(addr);
      break;

    case CMD_PROCESS:
      ProcessPBList(pb_addr);
      break;

    case CMD_MIX_AUXA:
    case CMD_MIX_AUXB:
      // These two commands are handled almost the same internally.
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      addr2_hi = m_cmdlist[curr_idx++];
      addr2_lo = m_cmdlist[curr_idx++];
      MixAUXSamples(cmd - CMD_MIX_AUXA, HILO_TO_32(addr), HILO_TO_32(addr2));
      break;

    case CMD_UPLOAD_LRS:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      UploadLRS(HILO_TO_32(addr));
      break;

    case CMD_SET_LR:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      SetMainLR(HILO_TO_32(addr));
      break;

    case CMD_UNK_08:
      curr_idx += 10;
      break;  // TODO: check

    case CMD_MIX_AUXB_NOWRITE:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      MixAUXSamples(1, 0, HILO_TO_32(addr));
      break;

    case CMD_UNK_0A:
    case CMD_UNK_0B:
    case CMD_UNK_0C:
      // nop in all 6 known ucodes we handle here
      break;

    case CMD_MORE:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      size = m_cmdlist[curr_idx++];

      CopyCmdList(HILO_TO_32(addr), size);
      curr_idx = 0;
      break;

    case CMD_OUTPUT:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      addr2_hi = m_cmdlist[curr_idx++];
      addr2_lo = m_cmdlist[curr_idx++];
      OutputSamples(HILO_TO_32(addr2), HILO_TO_32(addr));
      break;

    case CMD_END:
      end = true;
      break;

    case CMD_MIX_AUXB_LR:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      addr2_hi = m_cmdlist[curr_idx++];
      addr2_lo = m_cmdlist[curr_idx++];
      MixAUXBLR(HILO_TO_32(addr), HILO_TO_32(addr2));
      break;

    case CMD_SET_OPPOSITE_LR:
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      SetOppositeLR(HILO_TO_32(addr));
      break;

    case CMD_COMPRESSOR:
    {
      // 0x4e8a8b21 doesn't have this command, but it doesn't range-check
      // the value properly and ends up jumping into a mixer function
      u16 threshold = m_cmdlist[curr_idx++];
      u16 frames = m_cmdlist[curr_idx++];
      addr_hi = m_cmdlist[curr_idx++];
      addr_lo = m_cmdlist[curr_idx++];
      RunCompressor(threshold, frames, HILO_TO_32(addr), 5);
      break;
    }

    // Send the contents of AUXA LRS and AUXB S to RAM, and
    // mix data to MAIN LR and AUXB LR.
    case CMD_SEND_AUX_AND_MIX:
    {
      // Address for AUXA LRS upload
      u16 auxa_lrs_up_hi = m_cmdlist[curr_idx++];
      u16 auxa_lrs_up_lo = m_cmdlist[curr_idx++];

      // Address for AUXB S upload
      u16 auxb_s_up_hi = m_cmdlist[curr_idx++];
      u16 auxb_s_up_lo = m_cmdlist[curr_idx++];

      // Address to read data for Main L
      u16 main_l_dl_hi = m_cmdlist[curr_idx++];
      u16 main_l_dl_lo = m_cmdlist[curr_idx++];

      // Address to read data for Main R
      u16 main_r_dl_hi = m_cmdlist[curr_idx++];
      u16 main_r_dl_lo = m_cmdlist[curr_idx++];

      // Address to read data for AUXB L
      u16 auxb_l_dl_hi = m_cmdlist[curr_idx++];
      u16 auxb_l_dl_lo = m_cmdlist[curr_idx++];

      // Address to read data for AUXB R
      u16 auxb_r_dl_hi = m_cmdlist[curr_idx++];
      u16 auxb_r_dl_lo = m_cmdlist[curr_idx++];

      SendAUXAndMix(HILO_TO_32(auxa_lrs_up), HILO_TO_32(auxb_s_up), HILO_TO_32(main_l_dl),
                    HILO_TO_32(main_r_dl), HILO_TO_32(auxb_l_dl), HILO_TO_32(auxb_r_dl));
      break;
    }

    default:
      ++m_stats.unknown_mails;
      end = true;
      break;
    }
  }
}

AXMixControl AxMixer::ConvertMixerControl(u32 mixer_control)
{
  u32 ret = 0;

  // TODO: find other UCode versions with different mixer_control values
  if (kAxCrc == 0x4e8a8b21)
  {
    if (mixer_control & 0x0010)
    {
      // DPL2 mixing
      ret |= MIX_MAIN_L | MIX_MAIN_R;
      if ((mixer_control & 0x0006) == 0)
        ret |= MIX_AUXB_L | MIX_AUXB_R;
      if ((mixer_control & 0x0007) == 1)
        ret |= MIX_AUXA_L | MIX_AUXA_R | MIX_AUXA_S;
    }
    else
    {
      // non-DPL2 mixing
      ret |= MIX_MAIN_L | MIX_MAIN_R;
      if (mixer_control & 0x0001)
        ret |= MIX_AUXA_L | MIX_AUXA_R;
      if (mixer_control & 0x0002)
        ret |= MIX_AUXB_L | MIX_AUXB_R;
      if (mixer_control & 0x0004)
      {
        ret |= MIX_MAIN_S;
        if (ret & MIX_AUXA_L)
          ret |= MIX_AUXA_S;
        if (ret & MIX_AUXB_L)
          ret |= MIX_AUXB_S;
      }
    }
    if (mixer_control & 0x0008)
      ret |= MIX_ALL_RAMPS;
  }
  else
  {
    // newer GameCube ucodes
    if (mixer_control & 0x0001)
      ret |= MIX_MAIN_L;
    if (mixer_control & 0x0002)
      ret |= MIX_MAIN_R;
    if (mixer_control & 0x0004)
      ret |= MIX_MAIN_S;
    if (mixer_control & 0x0008)
      ret |= MIX_MAIN_L_RAMP | MIX_MAIN_R_RAMP | MIX_MAIN_S_RAMP;

    if (mixer_control & 0x0010)
      ret |= MIX_AUXA_L;
    if (mixer_control & 0x0020)
      ret |= MIX_AUXA_R;
    if (mixer_control & 0x0040)
      ret |= MIX_AUXA_L_RAMP | MIX_AUXA_R_RAMP;
    if (mixer_control & 0x0080)
      ret |= MIX_AUXA_S;
    if (mixer_control & 0x0100)
      ret |= MIX_AUXA_S_RAMP;

    if (mixer_control & 0x0200)
      ret |= MIX_AUXB_L;
    if (mixer_control & 0x0400)
      ret |= MIX_AUXB_R;
    if (mixer_control & 0x0800)
      ret |= MIX_AUXB_L_RAMP | MIX_AUXB_R_RAMP;
    if (mixer_control & 0x1000)
      ret |= MIX_AUXB_S;
    if (mixer_control & 0x2000)
      ret |= MIX_AUXB_S_RAMP;

    // TODO: 0x4000 is used for Dolby Pro 2 sound mixing
    // It selects the input surround channel for all AUXB mixing channels.
    // This will only matter once we have ITD support.
  }

  return (AXMixControl)ret;
}

void AxMixer::SetupProcessing(u32 init_addr)
{
  const std::array<BufferDesc, 9> buffers = {{
      {m_samples_main_left, 32},
      {m_samples_main_right, 32},
      {m_samples_main_surround, 32},
      {m_samples_auxA_left, 32},
      {m_samples_auxA_right, 32},
      {m_samples_auxA_surround, 32},
      {m_samples_auxB_left, 32},
      {m_samples_auxB_right, 32},
      {m_samples_auxB_surround, 32},
  }};
  InitMixingBuffers<5 /*ms*/>(init_addr, buffers);
}

void AxMixer::DownloadAndMixWithVolume(u32 addr, u16 vol_main, u16 vol_auxa, u16 vol_auxb)
{
  int* buffers_main[3] = {m_samples_main_left, m_samples_main_right, m_samples_main_surround};
  int* buffers_auxa[3] = {m_samples_auxA_left, m_samples_auxA_right, m_samples_auxA_surround};
  int* buffers_auxb[3] = {m_samples_auxB_left, m_samples_auxB_right, m_samples_auxB_surround};
  int** buffers[3] = {buffers_main, buffers_auxa, buffers_auxb};
  u16 volumes[3] = {vol_main, vol_auxa, vol_auxb};

  GuestMemory& memory = *m_memory;
  for (u32 i = 0; i < 3; ++i)
  {
    BeWords ptr(memory, addr);
    u16 volume = volumes[i];
    for (u32 j = 0; j < 3; ++j)
    {
      int* buffer = buffers[i][j];
      for (u32 k = 0; k < 5 * 32; ++k)
      {
        s64 sample = (s64)(s32)ptr.Next();
        sample *= volume;
        buffer[k] += (s32)(sample >> 15);
      }
    }
  }
}

// Determines if this version of the UCode has a PBLowPassFilter in its AXPB layout.
static bool HasLpf(u32 crc)
{
  return crc != 0x4E8A8B21;
}

// Read a PB from MRAM/ARAM
void AxMixer::ReadPB(u32 addr, AXPB& pb)
{
  GuestMemory& memory = *m_memory;
  if (HasLpf(kAxCrc))
  {
    u16* dst = (u16*)&pb;
    memory.CopyFromEmuSwapped<u16>(dst, addr, sizeof(pb));
  }
  else
  {
    // Skip lpf field.

    char* dst = (char*)&pb;

    constexpr size_t lpf_off = offsetof(AXPB, lpf);
    constexpr size_t lc_off = offsetof(AXPB, loop_counter);

    memory.CopyFromEmuSwapped<u16>((u16*)dst, addr, lpf_off);
    memset(dst + lpf_off, 0, lc_off - lpf_off);
    memory.CopyFromEmuSwapped<u16>((u16*)(dst + lc_off), addr + lpf_off, sizeof(pb) - lc_off);
  }
}

// Write a PB back to MRAM/ARAM
void AxMixer::WritePB(u32 addr, const AXPB& pb)
{
  GuestMemory& memory = *m_memory;
  if (HasLpf(kAxCrc))
  {
    const u16* src = (const u16*)&pb;
    memory.CopyToEmuSwapped<u16>(addr, src, sizeof(pb));
  }
  else
  {
    // We skip lpf in this layout.

    const char* src = (const char*)&pb;
    constexpr size_t lpf_off = offsetof(AXPB, lpf);
    constexpr size_t lc_off = offsetof(AXPB, loop_counter);

    memory.CopyToEmuSwapped<u16>(addr, (const u16*)src, lpf_off);
    memory.CopyToEmuSwapped<u16>(addr + lpf_off, (const u16*)(src + lc_off), sizeof(pb) - lc_off);
  }
}

void AxMixer::ProcessPBList(u32 pb_addr)
{
  // Samples per millisecond. In theory DSP sampling rate can be changed from
  // 32KHz to 48KHz, but AX always process at 32KHz.
  constexpr u32 spms = 32;

  AXPB pb;

  GuestMemory& memory = *m_memory;
  while (pb_addr)
  {
    AXBuffers buffers = {{m_samples_main_left, m_samples_main_right, m_samples_main_surround,
                          m_samples_auxA_left, m_samples_auxA_right, m_samples_auxA_surround,
                          m_samples_auxB_left, m_samples_auxB_right, m_samples_auxB_surround}};

    ReadPB(pb_addr, pb);

    PBUpdateData updates = LoadPBUpdates(memory, pb);

    for (int curr_ms = 0; curr_ms < 5; ++curr_ms)
    {
      ApplyUpdatesForMs(curr_ms, pb, pb.updates.num_updates, updates);

      ProcessVoice(m_accelerator.get(), pb, buffers, spms,
                   ConvertMixerControl(pb.mixer_control),
                   m_coeffs_valid ? m_coeffs.data() : nullptr, false);

      // Forward the buffers
      for (auto& ptr : buffers.ptrs)
        ptr += spms;
    }

    WritePB(pb_addr, pb);
    pb_addr = HILO_TO_32(pb.next_pb);
  }
}

void AxMixer::MixAUXSamples(int aux_id, u32 write_addr, u32 read_addr)
{
  int* buffers[3] = {nullptr};

  switch (aux_id)
  {
  case 0:
    buffers[0] = m_samples_auxA_left;
    buffers[1] = m_samples_auxA_right;
    buffers[2] = m_samples_auxA_surround;
    break;

  case 1:
    buffers[0] = m_samples_auxB_left;
    buffers[1] = m_samples_auxB_right;
    buffers[2] = m_samples_auxB_surround;
    break;
  }

  // First, we need to send the contents of our AUX buffers to the CPU.
  GuestMemory& memory = *m_memory;
  if (write_addr)
  {
    for (auto& buffer : buffers)
    {
      memory.CopyToEmuSwapped(write_addr, buffer, 5 * 32 * sizeof(int));
      write_addr += 5 * 32 * sizeof(int);
    }
  }

  // Then, we read the new temp from the CPU and add to our current
  // temp.
  BeWords ptr(memory, read_addr);

  for (auto& sample : m_samples_main_left)
    sample += (int)ptr.Next();
  for (auto& sample : m_samples_main_right)
    sample += (int)ptr.Next();
  for (auto& sample : m_samples_main_surround)
    sample += (int)ptr.Next();
}

void AxMixer::UploadLRS(u32 dst_addr)
{
  GuestMemory& memory = *m_memory;

  for (const auto& samples : {m_samples_main_left, m_samples_main_right, m_samples_main_surround})
  {
    memory.CopyToEmuSwapped(dst_addr, samples, 5 * 32 * sizeof(int));
    dst_addr += 5 * 32 * sizeof(int);
  }
}

void AxMixer::SetMainLR(u32 src_addr)
{
  GuestMemory& memory = *m_memory;
  BeWords ptr(memory, src_addr);
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    int samp = (int)ptr.Next();
    m_samples_main_left[i] = samp;
    m_samples_main_right[i] = samp;
    m_samples_main_surround[i] = 0;
  }
}

void AxMixer::RunCompressor(u16 threshold, u16 release_frames, u32 table_addr, u32 millis)
{
  // check for L/R samples exceeding the threshold
  bool triggered = false;
  for (u32 i = 0; i < 32 * millis; ++i)
  {
    if (std::abs(m_samples_main_left[i]) > int(threshold) ||
        std::abs(m_samples_main_right[i]) > int(threshold))
    {
      triggered = true;
      break;
    }
  }

  const u32 frame_byte_size = 32 * millis * sizeof(s16);
  u32 table_offset = 0;
  if (triggered)
  {
    // one attack frame based on previous frame
    table_offset = m_compressor_pos * frame_byte_size;
    // next frame will start release
    m_compressor_pos = release_frames;
  }
  else if (m_compressor_pos)
  {
    // release
    --m_compressor_pos;
    // the release ramps are located after the attack ramps
    constexpr u32 ATTACK_ENTRY_COUNT = 11;
    table_offset = (ATTACK_ENTRY_COUNT + m_compressor_pos) * frame_byte_size;
  }
  else
  {
    return;
  }

  // apply the selected ramp
  GuestMemory& memory = *m_memory;
  BeHalves ramp(memory, table_addr + table_offset);
  for (u32 i = 0; i < 32 * millis; ++i)
  {
    u16 coef = ramp.Next();
    m_samples_main_left[i] = (s64(m_samples_main_left[i]) * coef) >> 15;
    m_samples_main_right[i] = (s64(m_samples_main_right[i]) * coef) >> 15;
  }
}

void AxMixer::OutputSamples(u32 lr_addr, u32 surround_addr)
{
  GuestMemory& memory = *m_memory;
  memory.CopyToEmuSwapped(surround_addr, m_samples_main_surround, 5 * 32 * sizeof(int));

  // 32 samples per ms, 5 ms, 2 channels
  short buffer[5 * 32 * 2];

  // Output samples clamped to 16 bits and interlaced RLRLRLRLRL...
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    s16 left = ClampS16(m_samples_main_left[i]);
    s16 right = ClampS16(m_samples_main_right[i]);

    buffer[2 * i + 0] = static_cast<short>(Swap16(static_cast<u16>(right)));
    buffer[2 * i + 1] = static_cast<short>(Swap16(static_cast<u16>(left)));
  }

  memory.CopyToEmu(lr_addr, buffer, sizeof(buffer));
}

void AxMixer::MixAUXBLR(u32 ul_addr, u32 dl_addr)
{
  // Upload AUXB L/R
  GuestMemory& memory = *m_memory;
  memory.CopyToEmuSwapped(ul_addr, m_samples_auxB_left, sizeof(m_samples_auxB_left));
  memory.CopyToEmuSwapped(ul_addr + sizeof(m_samples_auxB_left), m_samples_auxB_right,
                          sizeof(m_samples_auxB_right));

  // Mix AUXB L/R to MAIN L/R, and replace AUXB L/R
  BeWords ptr(memory, dl_addr);
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    int samp = ptr.Next();
    m_samples_auxB_left[i] = samp;
    m_samples_main_left[i] += samp;
  }
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    int samp = ptr.Next();
    m_samples_auxB_right[i] = samp;
    m_samples_main_right[i] += samp;
  }
}

void AxMixer::SetOppositeLR(u32 src_addr)
{
  GuestMemory& memory = *m_memory;
  BeWords ptr(memory, src_addr);
  for (u32 i = 0; i < 5 * 32; ++i)
  {
    int inp = ptr.Next();
    m_samples_main_left[i] = -inp;
    m_samples_main_right[i] = inp;
    m_samples_main_surround[i] = 0;
  }
}

void AxMixer::SendAUXAndMix(u32 auxa_lrs_up, u32 auxb_s_up, u32 main_l_dl, u32 main_r_dl,
                            u32 auxb_l_dl, u32 auxb_r_dl)
{
  // Upload AUXA LRS
  GuestMemory& memory = *m_memory;
  memory.CopyToEmuSwapped(auxa_lrs_up, m_samples_auxA_left, 32 * 5 * sizeof(int));
  memory.CopyToEmuSwapped(auxa_lrs_up + 32 * 5 * sizeof(int), m_samples_auxA_right,
                          32 * 5 * sizeof(int));
  memory.CopyToEmuSwapped(auxa_lrs_up + 2 * 32 * 5 * sizeof(int), m_samples_auxA_surround,
                          32 * 5 * sizeof(int));

  // Upload AUXB S
  memory.CopyToEmuSwapped(auxb_s_up, m_samples_auxB_surround, sizeof(m_samples_auxB_surround));

  // Download buffers and addresses
  const std::array<int*, 4> dl_buffers{
      m_samples_main_left,
      m_samples_main_right,
      m_samples_auxB_left,
      m_samples_auxB_right,
  };
  const std::array<u32, 4> dl_addrs{
      main_l_dl,
      main_r_dl,
      auxb_l_dl,
      auxb_r_dl,
  };

  // Download and mix
  for (size_t i = 0; i < dl_buffers.size(); ++i)
  {
    BeWords dl_src(memory, dl_addrs[i]);
    for (size_t j = 0; j < 32 * 5; ++j)
      dl_buffers[i][j] += (int)dl_src.Next();
  }
}

namespace {

constexpr u32 kMaxMailPending = 1024;

void PushU8(std::vector<u8> &out, u8 v) { out.push_back(v); }
void PushU16(std::vector<u8> &out, u16 v) {
  out.push_back(static_cast<u8>(v & 0xFFu));
  out.push_back(static_cast<u8>((v >> 8) & 0xFFu));
}
void PushU32(std::vector<u8> &out, u32 v) {
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFFu));
}

struct BufReader {
  const u8 *data;
  std::size_t size;
  std::size_t pos = 0;
  bool ok = true;

  bool Need(std::size_t n) {
    if (!ok || pos > size || n > size - pos) {
      ok = false;
      return false;
    }
    return true;
  }
  bool U8(u8 &v) {
    if (!Need(1)) return false;
    v = data[pos++];
    return true;
  }
  bool Bool(bool &v) {
    u8 b = 0;
    if (!U8(b) || b > 1) { ok = false; return false; }
    v = b != 0;
    return true;
  }
  bool U16(u16 &v) {
    if (!Need(2)) return false;
    v = static_cast<u16>(data[pos]) | static_cast<u16>(static_cast<u16>(data[pos + 1]) << 8);
    pos += 2;
    return true;
  }
  bool U32(u32 &v) {
    if (!Need(4)) return false;
    v = static_cast<u32>(data[pos]) | (static_cast<u32>(data[pos + 1]) << 8) |
        (static_cast<u32>(data[pos + 2]) << 16) | (static_cast<u32>(data[pos + 3]) << 24);
    pos += 4;
    return true;
  }
  bool AtEnd() const { return ok && pos == size; }
};

} // namespace

void AxMixer::SaveState(std::vector<u8> &out) const {
  const auto &queue = m_out.Queue();
  PushU32(out, static_cast<u32>(queue.size()));
  for (const auto &[mail, irq] : queue) {
    PushU32(out, mail);
    PushU8(out, irq ? 1u : 0u);
  }
  PushU32(out, m_out.Last());

  PushU8(out, static_cast<u8>(m_program));
  PushU8(out, static_cast<u8>(m_mail_state));
  PushU32(out, m_next_parameter);
  PushU32(out, m_ucode_ram_address);
  PushU32(out, m_ucode_length);

  const int *const bufs[9] = {
      m_samples_main_left, m_samples_main_right, m_samples_main_surround,
      m_samples_auxA_left, m_samples_auxA_right, m_samples_auxA_surround,
      m_samples_auxB_left, m_samples_auxB_right, m_samples_auxB_surround,
  };
  for (const int *buf : bufs)
    for (int i = 0; i < 32 * 5; ++i)
      PushU32(out, static_cast<u32>(buf[i]));

  for (u16 v : m_cmdlist)
    PushU16(out, v);
  PushU32(out, m_cmdlist_size);
  PushU16(out, m_compressor_pos);

  PushU32(out, m_accelerator->GetStartAddress());
  PushU32(out, m_accelerator->GetEndAddress());
  PushU32(out, m_accelerator->GetCurrentAddress());
  PushU16(out, m_accelerator->GetSampleFormat());
  PushU16(out, static_cast<u16>(m_accelerator->GetGain()));
  PushU16(out, static_cast<u16>(m_accelerator->GetYn1()));
  PushU16(out, static_cast<u16>(m_accelerator->GetYn2()));
  PushU16(out, m_accelerator->GetPredScale());
  PushU16(out, m_accelerator->GetInput());
  PushU8(out, m_accelerator->GetReadsStopped() ? 1u : 0u);
}

bool AxMixer::ValidateState(const u8 *data, std::size_t size) {
  BufReader r{data, size};
  u32 mail_count = 0, last = 0, cmd_size = 0, tmp32 = 0;
  u16 tmp16 = 0;
  u8 prog = 0, mstate = 0;
  bool tmpb = false;
  if (!r.U32(mail_count) || mail_count > kMaxMailPending)
    return false;
  for (u32 i = 0; i < mail_count; ++i) {
    if (!r.U32(tmp32) || !r.Bool(tmpb))
      return false;
  }
  if (!r.U32(last) || !r.U8(prog) || prog > 2 || !r.U8(mstate) || mstate > 2 ||
      !r.U32(tmp32) || !r.U32(tmp32) || !r.U32(tmp32))
    return false;
  if (!r.Need(9u * 32u * 5u * 4u))
    return false;
  r.pos += 9u * 32u * 5u * 4u;
  if (!r.Need(512u * 2u))
    return false;
  r.pos += 512u * 2u;
  if (!r.U32(cmd_size) || cmd_size > 512 || !r.U16(tmp16))
    return false;
  if (!r.U32(tmp32) || !r.U32(tmp32) || !r.U32(tmp32) || !r.U16(tmp16) || !r.U16(tmp16) ||
      !r.U16(tmp16) || !r.U16(tmp16) || !r.U16(tmp16) || !r.U16(tmp16) || !r.Bool(tmpb))
    return false;
  return r.AtEnd();
}

bool AxMixer::LoadState(const u8 *data, std::size_t size) {
  if (!ValidateState(data, size))
    return false;
  BufReader r{data, size};
  u32 mail_count = 0, last = 0;
  r.U32(mail_count);
  std::deque<std::pair<u32, bool>> pending;
  for (u32 i = 0; i < mail_count; ++i) {
    u32 mail = 0;
    bool irq = false;
    r.U32(mail);
    r.Bool(irq);
    pending.emplace_back(mail, irq);
  }
  r.U32(last);
  m_out.Restore(std::move(pending), last);

  u8 prog = 0, mstate = 0;
  r.U8(prog);
  r.U8(mstate);
  m_program = static_cast<Program>(prog);
  m_mail_state = static_cast<MailState>(mstate);
  r.U32(m_next_parameter);
  r.U32(m_ucode_ram_address);
  r.U32(m_ucode_length);

  int *const bufs[9] = {
      m_samples_main_left, m_samples_main_right, m_samples_main_surround,
      m_samples_auxA_left, m_samples_auxA_right, m_samples_auxA_surround,
      m_samples_auxB_left, m_samples_auxB_right, m_samples_auxB_surround,
  };
  for (int *buf : bufs) {
    for (int i = 0; i < 32 * 5; ++i) {
      u32 v = 0;
      r.U32(v);
      buf[i] = static_cast<int>(v);
    }
  }
  for (u16 &v : m_cmdlist)
    r.U16(v);
  r.U32(m_cmdlist_size);
  r.U16(m_compressor_pos);

  u32 start = 0, end = 0, cur = 0;
  u16 fmt = 0, gain = 0, yn1 = 0, yn2 = 0, pred = 0, input = 0;
  bool stopped = false;
  r.U32(start);
  r.U32(end);
  r.U32(cur);
  r.U16(fmt);
  r.U16(gain);
  r.U16(yn1);
  r.U16(yn2);
  r.U16(pred);
  r.U16(input);
  r.Bool(stopped);
  m_accelerator->SetStartAddress(start);
  m_accelerator->SetEndAddress(end);
  m_accelerator->SetCurrentAddress(cur);
  m_accelerator->SetSampleFormat(fmt);
  m_accelerator->SetGain(static_cast<s16>(gain));
  m_accelerator->SetYn1(static_cast<s16>(yn1));
  m_accelerator->SetYn2(static_cast<s16>(yn2));
  m_accelerator->SetPredScale(pred);
  m_accelerator->SetInput(input);
  m_accelerator->SetReadsStopped(stopped);
  m_accelerator->acc_pb = nullptr;
  return true;
}

} // namespace gp7audio
