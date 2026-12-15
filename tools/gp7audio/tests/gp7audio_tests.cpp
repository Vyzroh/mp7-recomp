// Unit tests of the native audio core. No game files, no devices.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <cstdio>
#include <cstring>
#include <vector>

#include "ax_accelerator.hpp"
#include "ax_mixer.hpp"
#include "ax_structs.hpp"
#include "shadow_memory.hpp"

using namespace gp7audio;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                \
      ++g_failures;                                                                                \
    }                                                                                              \
  } while (0)
#define CHECK_EQ(a, b)                                                                             \
  do {                                                                                             \
    const auto _a = (a);                                                                           \
    const auto _b = (b);                                                                           \
    if (!(_a == _b)) {                                                                             \
      std::printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b,           \
                  static_cast<long long>(_a), static_cast<long long>(_b));                         \
      ++g_failures;                                                                                \
    }                                                                                              \
  } while (0)

constexpr u32 kRamSize = 0x01800000;

struct Machine {
  std::vector<u8> ram = std::vector<u8>(kRamSize, 0);
  std::vector<u8> aram_bytes = std::vector<u8>(0x01000000, 0);
  DirectMemory memory{ram.data(), kRamSize};
  Aram aram{aram_bytes.data()};
  AxMixer mixer{&memory, &aram};
  int raises = 0;

  Machine() {
    mixer.Out().SetRaise([](void *user, int) { ++static_cast<Machine *>(user)->raises; }, this);
  }
  void Put16(u32 address, u16 value) {
    ram[address] = static_cast<u8>(value >> 8);
    ram[address + 1] = static_cast<u8>(value);
  }
  u16 Get16(u32 address) const { return static_cast<u16>(ram[address] << 8 | ram[address + 1]); }
};

// 32 bytes whose Ector hash is `target`: each byte's bit 0 lands on a different
// bit of the result, because 3 and 32 have no common factor.
std::vector<u8> BytesWithHash(u32 target) {
  std::vector<u8> bytes(32);
  for (u32 i = 0; i < 32; ++i)
    bytes[i] = (target >> ((3 * (32 - i)) % 32)) & 1;
  return bytes;
}

// The library's boot sequence for the AX program (DSPAddTask's mails).
void Boot(Machine &m) {
  const auto image = BytesWithHash(AxMixer::kAxCrc);
  std::memcpy(m.ram.data() + 0x26D3A0, image.data(), image.size());
  m.mixer.Reset();
  CHECK(m.mixer.Out().HasMail());
  CHECK_EQ(m.mixer.Out().Read(), 0x8071FEEDu);
  CHECK(!m.mixer.Out().HasMail());
  const u32 boot[] = {0x80F3A001, 0x8026D3A0, 0x80F3C002, 0x00000000, 0x80F3A002,
                      static_cast<u32>(image.size()), 0x80F3B002, 0, 0x80F3D001, 0x0010};
  for (u32 mail : boot)
    m.mixer.HandleMail(mail);
}

void TestHash() {
  const u8 data[] = {1, 2, 3, 4};
  u32 crc = 0;
  for (u8 b : data) {
    crc ^= b;
    crc = (crc << 3) | (crc >> 29);
  }
  CHECK_EQ(HashEctor(data, 4), crc);
  const auto bytes = BytesWithHash(AxMixer::kAxCrc);
  CHECK_EQ(HashEctor(bytes.data(), bytes.size()), AxMixer::kAxCrc);
}

void TestBoot() {
  Machine m;
  Boot(m);
  CHECK(!m.mixer.GetStats().wrong_program);
  CHECK_EQ(m.mixer.GetStats().last_crc, AxMixer::kAxCrc);
  CHECK_EQ(m.raises, 1);
  CHECK(m.mixer.Out().HasMail());
  CHECK_EQ(m.mixer.Out().Read(), 0xDCD10000u);
  // The top bit reads as clear after the mail was taken.
  CHECK(!m.mixer.Out().HasMail());
  CHECK_EQ(m.mixer.Out().Read(), 0x5CD10000u);

  // A mail without the loader prefix is echoed with 0xFEEE in the ROM.
  Machine rom;
  rom.mixer.Reset();
  rom.mixer.Out().Read();
  rom.mixer.HandleMail(0x12345678);
  CHECK_EQ(rom.mixer.Out().Read(), 0xFEEE5678u);
  CHECK_EQ(rom.raises, 0);

  // Another program stops the DSP.
  Machine other;
  other.mixer.Reset();
  other.mixer.Out().Read();
  const u32 boot[] = {0x80F3A001, 0x80001000, 0x80F3A002, 32, 0x80F3D001, 0x10};
  for (u32 mail : boot)
    other.mixer.HandleMail(mail);
  CHECK(other.mixer.GetStats().wrong_program);
  CHECK(!other.mixer.Out().HasMail());
}

void TestMailbox() {
  Mailbox box;
  int raises = 0;
  box.SetRaise([](void *user, int) { ++*static_cast<int *>(user); }, &raises);
  box.Push(0x80000001, true);
  CHECK_EQ(raises, 1);
  // The second interrupt waits until the first mail was read.
  box.Push(0x80000002, true);
  CHECK_EQ(raises, 1);
  CHECK_EQ(box.Read(), 0x80000001u);
  CHECK_EQ(raises, 2);
  CHECK_EQ(box.Read(), 0x80000002u);
  CHECK_EQ(raises, 2);
  CHECK(!box.HasMail());
}

void TestAdpcm() {
  std::vector<u8> aram_bytes(0x10000, 0);
  Aram aram{aram_bytes.data()};
  HLEAccelerator acc(&aram);
  AXPB pb{};
  acc.acc_pb = &pb;
  // One frame at byte 0x100: header (scale 2, coefficient pair 0), then 14 nibbles.
  aram_bytes[0x100] = 0x01;
  const s8 nibbles[14] = {1, 2, 3, 7, -8, -1, 0, 4, 5, 6, -2, -3, -4, -5};
  for (int i = 0; i < 14; ++i) {
    u8 &byte = aram_bytes[0x101 + i / 2];
    const u8 nibble = static_cast<u8>(nibbles[i]) & 0xF;
    byte = static_cast<u8>(i % 2 ? (byte | nibble) : (nibble << 4));
  }
  const s16 coefs[16] = {};
  acc.SetSampleFormat(0);  // ADPCM
  acc.SetStartAddress(0x200);
  acc.SetEndAddress(0x2FF);
  acc.SetCurrentAddress(0x202);
  acc.SetPredScale(0x01);
  acc.SetYn1(0);
  acc.SetYn2(0);
  for (int i = 0; i < 14; ++i)
    CHECK_EQ(static_cast<s16>(acc.ReadSample(coefs)), static_cast<s16>(nibbles[i] * 2));
  // With a predictor: y = scale * n + (c1 * y1 + c2 * y2 + 0x400) >> 11.
  const s16 coefs2[16] = {2048, -1024};
  aram_bytes[0x120] = 0x00;
  aram_bytes[0x121] = 0x10;  // nibbles 1, 0
  acc.SetCurrentAddress(0x242);
  acc.SetPredScale(0x00);
  acc.SetYn1(100);
  acc.SetYn2(50);
  CHECK_EQ(static_cast<s16>(acc.ReadSample(coefs2)), static_cast<s16>(1 + 100 - 25));
  CHECK_EQ(static_cast<s16>(acc.ReadSample(coefs2)), static_cast<s16>(0 + 76 - 50));
}

// One PCM16 voice at 1:1, full volume, into main left and right, then the output
// command: every output frame is the sample value, right first, big-endian.
void TestVoiceMix() {
  Machine m;
  Boot(m);
  m.mixer.Out().Read();

  constexpr u32 kPb = 0x00100000, kInit = 0x00101000, kOut = 0x00102000, kSurround = 0x00103000;
  constexpr u32 kList = 0x00104000;
  constexpr u32 kSampleAddr = 0x1000;  // in 16-bit samples
  for (u32 i = 0; i < 400; ++i) {
    m.aram_bytes[(kSampleAddr + i) * 2] = 0x20;
    m.aram_bytes[(kSampleAddr + i) * 2 + 1] = 0x00;
  }

  AXPB pb{};
  pb.src_type = 2;  // nearest: no rate conversion
  pb.mixer_control = 0x0003;  // main left, main right
  pb.running = 1;
  pb.mixer.main_left.volume = 0x8000;
  pb.mixer.main_right.volume = 0x4000;
  pb.vol_env.cur_volume = 0x7FFF;
  pb.audio_addr.sample_format = 0x0A;  // PCM16
  pb.audio_addr.loop_addr_lo = kSampleAddr;
  pb.audio_addr.end_addr_lo = kSampleAddr + 1000;
  pb.audio_addr.cur_addr_lo = kSampleAddr;
  pb.adpcm.gain = 0x0800;
  pb.src.ratio_hi = 1;
  m.memory.CopyToEmuSwapped(kPb, reinterpret_cast<const u16 *>(&pb), sizeof(pb));

  const u16 list[] = {0x0000, kInit >> 16, kInit & 0xFFFF,           // setup (all zero)
                      0x0002, kPb >> 16,   kPb & 0xFFFF,             // first voice
                      0x0003,                                         // process
                      0x000E, kSurround >> 16, kSurround & 0xFFFF,   // output
                      kOut >> 16, kOut & 0xFFFF,
                      0x000F};
  for (u32 i = 0; i < std::size(list); ++i)
    m.Put16(kList + i * 2, list[i]);

  const int raises_before = m.raises;
  m.mixer.HandleMail(0xBABE0000 | static_cast<u32>(std::size(list)));
  m.mixer.HandleMail(kList);
  CHECK_EQ(m.mixer.GetStats().command_lists, 1u);
  CHECK_EQ(m.raises, raises_before + 1);
  CHECK_EQ(m.mixer.Out().Read(), 0xDCD10002u);  // yield

  // 0x2000 * 0x7FFF >> 15 = 0x1FFF; left at volume 1.0, right at 0.5.
  for (u32 i = 0; i < 160; ++i) {
    CHECK_EQ(m.Get16(kOut + i * 4 + 0), 0x0FFFu);  // right
    CHECK_EQ(m.Get16(kOut + i * 4 + 2), 0x1FFFu);  // left
    if (g_failures)
      break;
  }
  // The voice moved 160 samples on.
  AXPB after{};
  m.memory.CopyFromEmuSwapped(reinterpret_cast<u16 *>(&after), kPb, sizeof(after));
  CHECK_EQ(after.audio_addr.cur_addr_lo, kSampleAddr + 160);
  CHECK_EQ(after.running, 1);

  // The next task mail goes back to waiting for a list.
  m.mixer.HandleMail(0xCDD10003);
  m.mixer.HandleMail(0xBABE0000 | static_cast<u32>(std::size(list)));
  m.mixer.HandleMail(kList);
  CHECK_EQ(m.mixer.GetStats().command_lists, 2u);
}

void TestShadow() {
  std::vector<u8> ram(0x10000, 0);
  ram[0x2000] = 0x11;
  ShadowMemory shadow;
  shadow.Attach(ram.data(), static_cast<u32>(ram.size()));
  CHECK(!shadow.Dirty());
  CHECK_EQ(shadow.ReadU16(0x80002000), 0x1100u);
  u8 *w = shadow.WriteRange(0x2100, 4);
  CHECK(w != nullptr);
  w[0] = 1;
  w[1] = 2;
  w[2] = 3;
  w[3] = 4;
  CHECK_EQ(ram[0x2100], 0);  // RAM untouched
  ram[0x2100] = 1;
  ram[0x2101] = 2;
  ram[0x2102] = 9;  // differs
  ram[0x2103] = 4;
  ram[0x2200] = 7;  // not written by the shadow: not compared
  auto result = shadow.CompareAndReset();
  CHECK_EQ(result.written, 4u);
  CHECK_EQ(result.different, 1u);
  CHECK_EQ(result.first_address, 0x2102u);
  CHECK(!shadow.Dirty());
  // A new frame sees RAM again.
  CHECK_EQ(shadow.ReadU16(0x2102), 0x0904u);
}

} // namespace

int main() {
  TestHash();
  TestMailbox();
  TestBoot();
  TestAdpcm();
  TestVoiceMix();
  TestShadow();
  if (g_failures) {
    std::printf("%d failures\n", g_failures);
    return 1;
  }
  std::printf("gp7audio tests passed\n");
  return 0;
}
