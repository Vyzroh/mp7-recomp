// The GameCube microphone: sound comes straight from the host's default input
// device.
//
// This replaces the functions of the MIC library that send commands to slot B.
// The others only read the library's variables and stay recompiled code. The
// console writes the sound to the ring buffer in interrupts; here that happens
// when the game looks at the buffer.
#include "mp7_hle.hpp"
#include "mp7_region.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <vector>

namespace mp7::hle {
namespace {

// The library's variables. There is one block for each slot (104 B in USA, 108 B in EU/JP).
Region::Mic s_mic = ActiveRegion().mic;
constexpr u32 kResult = 0, kAttached = 4, kActive = 8, kWaitingThreads = 12;
constexpr u32 kExiCallback = 20, kTransferCallback = 24, kDetachCallback = 28;
constexpr u32 kApiCallback = 32, kUnlockCallback = 36, kControlCallback = 40;
constexpr u32 kStatus = 44, kOverflows = 56, kUnitSize = 60, kSampleRate = 64, kGain = 68;
constexpr u32 kRing = 72, kRingSpace = 76, kRingSize = 80, kTop = 84;
constexpr u32 kButton = 88, kLastButton = 92, kButtonTime = 96;

constexpr u32 kStatusActive = 0x8000, kStatusGain = 0x0400;
constexpr u32 kButtonPressed = 0x10;

constexpr s32 kOk = 0, kNoDevice = -3, kAlreadyDone = -4, kBadArgument = -128;

constexpr u32 kSlots = 2;
constexpr u32 kMicrophoneSlot = 1;

// This game never changes the rate or the size of one transfer.
constexpr u32 kRate = 11025;
constexpr u32 kUnitBytes = 32;
constexpr s64 kUnitSamples = kUnitBytes / sizeof(s16);

// Sound of the host that the game hasn't taken yet.
class Capture {
public:
  void Start(Host &host, u64 ticks) {
    Stop(host);
    m_start_ticks = ticks;
    m_taken = 0;
    if (const char *path = std::getenv("MP7_MIC_TEST_WAV")) {
      LoadWav(path);
      return;
    }
    if (!host.OpenMic(kRate, static_cast<u32>(kUnitSamples), OnData, this))
      std::cerr << "microphone: no sound input\n";
  }

  void Stop(Host &host) {
    host.CloseMic();
    const std::lock_guard lock(m_mutex);
    m_samples.clear();
    m_wav.clear();
  }
  void ResetTiming(u64 ticks) {
    m_start_ticks = ticks;
    m_taken = 0;
  }

  // Whole transfer units. The rate is the one of the host's device. Silence comes
  // in front if too little arrived, because the game waits for a number of samples.
  std::vector<s16> Take(u64 ticks, u32 ticks_per_second) {
    s64 due = static_cast<s64>((ticks - m_start_ticks) * kRate / ticks_per_second) - m_taken;
    if (due > kMaxSamples) { // nobody looked for a long time; this is more than the ring holds
      m_taken += due - kMaxSamples;
      due = kMaxSamples;
    }
    std::vector<s16> samples;
    if (!m_wav.empty()) {
      for (s64 i = 0; i < due / kUnitSamples * kUnitSamples; ++i)
        samples.push_back(m_wav[(m_taken + i) % m_wav.size()]);
    } else {
      const std::lock_guard lock(m_mutex);
      const auto end = m_samples.begin() + m_samples.size() / kUnitSamples * kUnitSamples;
      samples.assign(m_samples.begin(), end);
      m_samples.erase(m_samples.begin(), end);
      const s64 missing = due - kMaxDelay - static_cast<s64>(samples.size());
      if (missing >= kUnitSamples)
        samples.insert(samples.begin(), missing / kUnitSamples * kUnitSamples, 0);
    }
    // A host that is ahead doesn't get a credit for it.
    m_taken += std::min<s64>(samples.size(), std::max<s64>(due, 0));
    return samples;
  }

private:
  static constexpr s64 kMaxDelay = kRate / 10;
  static constexpr s64 kMaxSamples = kRate;

  static void OnData(void *user, const s16 *samples, long count) {
    auto *self = static_cast<Capture *>(user);
    const std::lock_guard lock(self->m_mutex);
    self->m_samples.insert(self->m_samples.end(), samples, samples + count);
    if (std::ssize(self->m_samples) > kMaxSamples)
      self->m_samples.erase(self->m_samples.begin(), self->m_samples.end() - kMaxSamples);
  }

  // For tests: a 16-bit mono file, played again and again.
  void LoadWav(const char *path) {
    std::ifstream file(path, std::ios::binary);
    const std::vector<char> data{std::istreambuf_iterator<char>(file), {}};
    const auto word = [&](std::size_t at) {
      u32 value = 0;
      std::memcpy(&value, data.data() + at, sizeof(value));
      return value;
    };
    u32 rate = 0;
    for (std::size_t at = 12; at + 8 <= data.size();) {
      const std::size_t size = std::min<std::size_t>(word(at + 4), data.size() - at - 8);
      if (std::memcmp(&data[at], "fmt ", 4) == 0 && size >= 16) {
        rate = word(at + 12);
        if (word(at + 8) != 0x00010001 || word(at + 20) >> 16 != 16)
          rate = 0;
      } else if (std::memcmp(&data[at], "data", 4) == 0 && rate && size >= 2) {
        const u64 count = size / 2;
        for (u64 i = 0; i * rate / kRate < count; ++i) {
          s16 sample;
          std::memcpy(&sample, &data[at + 8 + 2 * (i * rate / kRate)], sizeof(sample));
          m_wav.push_back(sample);
        }
      }
      at += 8 + size + (size & 1);
    }
    if (m_wav.empty())
      std::cerr << "microphone: " << path << " isn't a 16-bit mono WAV file\n";
  }

  std::mutex m_mutex;
  std::deque<s16> m_samples;  // from the device
  std::vector<s16> m_wav;
  u64 m_start_ticks = 0;
  s64 m_taken = 0;
};

// Never destroyed, because the device can still deliver sound while the program ends.
Capture &GetCapture() {
  static auto *const capture = new Capture;
  return *capture;
}

bool IsPresent(u32 slot) {
  return slot == kMicrophoneSlot && host::Current().MicrophoneInSlotB();
}

// 0 if there is no such slot or MICInit wasn't called.
u32 Block(CPUState *cpu, u32 slot) {
  return slot < kSlots && Read32(cpu, Small(cpu, s_mic.initialized))
             ? s_mic.blocks + slot * s_mic.block_size
             : 0;
}

bool Return(CPUState *cpu, s32 result) {
  cpu->gpr[3] = static_cast<u32>(result);
  return true;
}

// The library also starts a timer here that looks at the microphone's state every
// 5 ms. Nothing needs it now.
bool MicInit(Host &host, CPUState *cpu) {
  if (Read32(cpu, Small(cpu, s_mic.initialized)))
    return true;
  GetCapture().Stop(host);  // the game was started again
  for (u32 slot = 0; slot < kSlots; ++slot) {
    const u32 block = s_mic.blocks + slot * s_mic.block_size;
    if (u8 *memory = Pointer(cpu, block, s_mic.block_size))
      std::memset(memory, 0, s_mic.block_size);
    Write32(cpu, block + kResult, static_cast<u32>(kNoDevice));
  }
  Write32(cpu, Small(cpu, s_mic.initialized), 1);
  return true;
}

bool MicProbeEx(Host &, CPUState *cpu) {
  const u32 slot = cpu->gpr[3];
  const s32 result = slot >= kSlots ? kBadArgument : IsPresent(slot) ? kOk : kNoDevice;
  // One line when the answer for slot B changes (the first probe included).
  static s32 last_b = 1;
  if (slot == kMicrophoneSlot && result != last_b) {
    last_b = result;
    std::cerr << "microphone: the game probed slot B: " << (result == kOk ? "present" : "none") << "\n";
  }
  return Return(cpu, result);
}

// The ...Async functions are only called by their waiting versions. Everything is
// done when they return, so there is nobody to wake with the callback.
bool MicMountAsync(Host &, CPUState *cpu) {
  const u32 *const gpr = cpu->gpr;
  const u32 block = Block(cpu, gpr[3]);
  if (!block)
    return Return(cpu, kBadArgument);
  if (Read32(cpu, block + kAttached)) {
    Write32(cpu, block + kResult, static_cast<u32>(kAlreadyDone));
    return Return(cpu, kAlreadyDone);
  }
  if (!IsPresent(gpr[3])) {
    Write32(cpu, block + kResult, static_cast<u32>(kNoDevice));
    return Return(cpu, kNoDevice);
  }
  const u32 ring = (gpr[4] + 31) & ~31u;
  const u32 space = gpr[5] - (ring - gpr[4]);
  for (const u32 offset : {kActive, kExiCallback, kTransferCallback, kApiCallback, kUnlockCallback,
                           kControlCallback, kStatus, kGain, kTop, kButton, kLastButton,
                           kButtonTime})
    Write32(cpu, block + offset, 0);
  Write32(cpu, block + kDetachCallback, gpr[6]);
  Write32(cpu, block + kUnitSize, kUnitBytes);
  Write32(cpu, block + kSampleRate, kRate);
  Write32(cpu, block + kRing, ring);
  Write32(cpu, block + kRingSpace, space);
  Write32(cpu, block + kRingSize, space / kUnitBytes * kUnitBytes);
  Write32(cpu, block + kAttached, 1);
  Write32(cpu, block + kResult, kOk);
  return Return(cpu, kOk);
}

// What the library checks before every command.
s32 CheckIdle(CPUState *cpu, u32 block) {
  if (!block)
    return kBadArgument;
  if (!Read32(cpu, block + kAttached))
    return kNoDevice;
  return Read32(cpu, block + kActive) ? kAlreadyDone : kOk;
}

bool MicUnmount(Host &, CPUState *cpu) {
  const u32 block = Block(cpu, cpu->gpr[3]);
  const s32 result = CheckIdle(cpu, block);
  if (result == kOk) {
    Write32(cpu, block + kResult, static_cast<u32>(kNoDevice));
    Write32(cpu, block + kAttached, 0);
    Write32(cpu, block + kOverflows, 0);
  }
  return Return(cpu, result);
}

// Like the emulated microphone, this only remembers the gain.
bool MicSetGainAsync(Host &, CPUState *cpu) {
  const u32 block = Block(cpu, cpu->gpr[3]);
  const u32 gain = cpu->gpr[4];
  if (gain != 0 && gain != 15)
    return Return(cpu, kBadArgument);
  const s32 result = CheckIdle(cpu, block);
  if (result == kOk) {
    const u32 status = Read32(cpu, block + kStatus) & ~kStatusGain;
    Write32(cpu, block + kStatus, gain ? status | kStatusGain : status);
    Write32(cpu, block + kGain, gain);
    Write32(cpu, block + kResult, kOk);
  }
  return Return(cpu, result);
}

bool MicStartAsync(Host &host, CPUState *cpu) {
  const u32 block = Block(cpu, cpu->gpr[3]);
  const s32 result = CheckIdle(cpu, block);
  if (result == kOk) {
    const u32 size = Read32(cpu, block + kRingSize);
    if (u8 *ring = Pointer(cpu, Read32(cpu, block + kRing), size))
      std::memset(ring, 0, size);
    Write32(cpu, block + kOverflows, 0);
    Write32(cpu, block + kTop, 0);
    Write32(cpu, block + kStatus, Read32(cpu, block + kStatus) | kStatusActive);
    Write32(cpu, block + kActive, 1);
    Write32(cpu, block + kResult, kOk);
    GetCapture().Start(host, host.Ticks());
  }
  return Return(cpu, result);
}

bool MicStopAsync(Host &host, CPUState *cpu) {
  const u32 block = Block(cpu, cpu->gpr[3]);
  const s32 result = CheckIdle(cpu, block);
  if (result != kOk && result != kAlreadyDone)
    return Return(cpu, result);
  if (Read32(cpu, block + kActive))
    GetCapture().Stop(host);
  Write32(cpu, block + kStatus, Read32(cpu, block + kStatus) & ~kStatusActive);
  Write32(cpu, block + kActive, 0);
  Write32(cpu, block + kResult, kOk);
  return Return(cpu, kOk);
}

// Puts new sound into the ring buffer, then lets the library's own code read it.
bool UpdateRing(Host &host, CPUState *cpu) {
  const u32 block = Block(cpu, cpu->gpr[3]);
  if (!block || !Read32(cpu, block + kActive))
    return false;
  const u32 size = Read32(cpu, block + kRingSize);
  u8 *const ring = Pointer(cpu, Read32(cpu, block + kRing), size);
  if (!ring || !size)
    return false;
  u32 top = Read32(cpu, block + kTop);
  for (const s16 sample : GetCapture().Take(host.Ticks(), host.TicksPerSecond())) {
    Store16(ring + top, static_cast<u16>(sample));
    top += sizeof(u16);
    if (top >= size)
      top = 0;
  }
  Write32(cpu, block + kTop, top);
  return false;
}

// The microphone in slot B uses the button of the second controller's setup.
bool UpdateButton(Host &host, CPUState *cpu) {
  if (const u32 block = Block(cpu, cpu->gpr[3]); block && Read32(cpu, block + kAttached))
    Write32(cpu, block + kButton, host.MicButton(kMicrophoneSlot) ? kButtonPressed : 0);
  return false;
}

} // namespace

void AddMic(Functions *functions) {
  s_mic = ActiveRegion().mic;
  functions->insert(functions->end(), {{s_mic.mic_init, MicInit, "MICInit"},
                                       {s_mic.mic_probe_ex, MicProbeEx, "MICProbeEx"},
                                       {s_mic.mic_mount_async, MicMountAsync, "MICMountAsync"},
                                       {s_mic.mic_unmount, MicUnmount, "MICUnmount"},
                                       {s_mic.mic_set_gain_async, MicSetGainAsync, "MICSetGainAsync"},
                                       {s_mic.mic_get_button, UpdateButton, "MICGetButton"},
                                       {s_mic.mic_start_async, MicStartAsync, "MICStartAsync"},
                                       {s_mic.mic_stop_async, MicStopAsync, "MICStopAsync"},
                                       {s_mic.mic_get_current_top, UpdateRing, "MICGetCurrentTop"},
                                       {s_mic.mic_get_samples_left, UpdateRing, "MICGetSamplesLeft"},
                                       {s_mic.mic_get_samples, UpdateRing, "MICGetSamples"}});
}

void MicOnStateLoad(Host &host) {
  GetCapture().Stop(host);
  GetCapture().ResetTiming(host.Ticks());
}

} // namespace mp7::hle
