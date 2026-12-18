// Test of src/cheats.cpp on a fake MEM1. Prints one line per failure and
// "cheats_test: N checks OK" at the end; exit code 0 only if all pass.
// Run by tests/test_cheat_codes.py. All codes here are made up for the test.

#include "cheats.hpp"

#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

using namespace gp7::cheats;

namespace {

int g_checks = 0, g_failed = 0;

void Check(bool ok, const char *what, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL line %d: %s\n", line, what);
  }
}
#define CHECK(x) Check((x), #x, __LINE__)

constexpr std::uint32_t kSize = 0x01800000;

struct Ram {
  std::vector<std::uint8_t> m = std::vector<std::uint8_t>(kSize, 0);
  std::uint32_t r32(std::uint32_t a) const {
    a &= 0x1FFFFFFF;
    return (m[a] << 24) | (m[a + 1] << 16) | (m[a + 2] << 8) | m[a + 3];
  }
  std::uint32_t r16(std::uint32_t a) const {
    a &= 0x1FFFFFFF;
    return (m[a] << 8) | m[a + 1];
  }
  std::uint32_t r8(std::uint32_t a) const { return m[a & 0x1FFFFFFF]; }
  void w32(std::uint32_t a, std::uint32_t v) {
    a &= 0x1FFFFFFF;
    m[a] = v >> 24; m[a + 1] = v >> 16; m[a + 2] = v >> 8; m[a + 3] = v;
  }
};

struct Run {
  Engine engine;
  std::vector<std::string> log;
  Run() { engine.SetLog([this](const std::string &l) { log.push_back(l); }); }
  bool Logged(const std::string &text) const {
    for (const auto &l : log)
      if (l.find(text) != std::string::npos)
        return true;
    return false;
  }
  int Count(const std::string &text) const {
    int n = 0;
    for (const auto &l : log)
      n += l.find(text) != std::string::npos;
    return n;
  }
};

std::vector<Code> Parse(const std::string &ini, std::vector<std::string> *messages = nullptr) {
  std::istringstream in(ini);
  return ParseIni(in, messages);
}

void TestParse() {
  const auto codes = Parse(
      "# GP7E01 - test\n[Core]\nStaticRecompIdlePC = 0x800A5248\n"
      "[Gecko]\n$Coins [tester]\n*a note\n04300000 0000270F\n"
      "$Off code\n04300004 00000001\n"
      "+$Inline on\n04300008 00000002\n"
      "$Disabled again\n0430000C 00000003\n"
      "[Gecko_Enabled]\n$Coins\n$Disabled again\n$16:9 Widescreen\n"
      "[Gecko_Disabled]\n$Disabled again\n"
      "[ActionReplay]\n$AR one\n04300010 00000005\n"
      "[ActionReplay_Enabled]\n$AR one\n");
  CHECK(codes.size() == 5);
  if (codes.size() != 5)
    return;
  CHECK(codes[0].name == "Coins" && codes[0].enabled && codes[0].lines.size() == 1);
  CHECK(codes[0].lines[0].address == 0x04300000 && codes[0].lines[0].data == 0x270F);
  CHECK(codes[1].name == "Off code" && !codes[1].enabled);
  CHECK(codes[2].name == "Inline on" && codes[2].enabled);
  CHECK(codes[3].name == "Disabled again" && !codes[3].enabled);
  CHECK(codes[4].kind == Kind::ActionReplay && codes[4].name == "AR one" && codes[4].enabled);
}

void TestGeckoWrites() {
  Ram ram;
  Run run;
  run.engine.Load(Parse(
      "[Gecko]\n$All\n"
      "00300000 00020041\n"           // 8-bit 0x41 three times
      "02300010 0001BEEF\n"           // 16-bit 0xBEEF twice
      "04300020 12345678\n"           // 32-bit
      "06300030 00000005\n"           // string, 5 bytes
      "48656C6C 6F000000\n"
      "08300040 00000010\n"           // slide: 32-bit, 3 writes, +8 address, +1 value
      "20020008 00000001\n"
      "[Gecko_Enabled]\n$All\n"));
  CHECK(run.engine.ActiveCount() == 1);
  run.engine.Apply(ram.m.data(), kSize);
  CHECK(ram.r8(0x80300000) == 0x41 && ram.r8(0x80300002) == 0x41 && ram.r8(0x80300003) == 0);
  CHECK(ram.r16(0x80300010) == 0xBEEF && ram.r16(0x80300012) == 0xBEEF && ram.r16(0x80300014) == 0);
  CHECK(ram.r32(0x80300020) == 0x12345678);
  CHECK(ram.r8(0x80300030) == 'H' && ram.r8(0x80300034) == 'o' && ram.r8(0x80300035) == 0);
  CHECK(ram.r32(0x80300040) == 0x10 && ram.r32(0x80300048) == 0x11 && ram.r32(0x80300050) == 0x12 &&
        ram.r32(0x80300058) == 0);
  // Applied again every field: a value the game changed is written back.
  ram.w32(0x80300020, 0);
  run.engine.Apply(ram.m.data(), kSize);
  CHECK(ram.r32(0x80300020) == 0x12345678);
}

void TestGeckoConditionals() {
  Ram ram;
  ram.w32(0x80310000, 7);
  ram.w32(0x80310004, 0x00AB1234);
  Run run;
  run.engine.Load(Parse(
      "[Gecko]\n$If\n"
      "20310000 00000007\n"   // if == 7 (true)
      "04320000 00000001\n"
      "22310000 00000007\n"   // if != 7 (false), nested
      "04320004 00000001\n"
      "E2100000 00000000\n"   // else (no endif, flip): now true
      "04320008 00000001\n"
      "E2000002 00000000\n"   // endif x2
      "20310000 00000008\n"   // if == 8 (false)
      "0432000C 00000001\n"
      "E2000001 00000000\n"
      "04320010 00000001\n"   // after endif: runs
      "2A310006 00001234\n"   // 16-bit != (no mask): 0x1234 != 0x1234 false
      "04320014 00000001\n"
      "28310007 FF000034\n"   // endif bit set, then (16-bit at 0x80310006 & ~FF00) == 0x34: true
      "04320018 00000001\n"
      "E0000000 80008000\n"
      "[Gecko_Enabled]\n$If\n"));
  run.engine.Apply(ram.m.data(), kSize);
  CHECK(ram.r32(0x80320000) == 1);
  CHECK(ram.r32(0x80320004) == 0);
  CHECK(ram.r32(0x80320008) == 1);
  CHECK(ram.r32(0x8032000C) == 0);
  CHECK(ram.r32(0x80320010) == 1);
  CHECK(ram.r32(0x80320014) == 0);
  CHECK(ram.r32(0x80320018) == 1);
}

void TestGeckoBaseAndPointer() {
  Ram ram;
  ram.w32(0x80330000, 0x80340000);  // a pointer
  Run run;
  run.engine.Load(Parse(
      "[Gecko]\n$Ptr\n"
      "48000000 80330000\n"   // po = [0x80330000]
      "14000010 0000002A\n"   // [po + 0x10] = 42
      "42000000 80350000\n"   // ba = 0x80350000
      "04000004 00000063\n"   // [ba + 4] = 99
      "44000000 80350100\n"   // [0x80350100] = ba
      "42010000 00000100\n"   // ba += ... Y=1: ba = ba + 0x100
      "04000000 00000005\n"
      "E0000000 80008000\n"
      "04360000 00000006\n"   // ba back to 0x80000000
      "[Gecko_Enabled]\n$Ptr\n"));
  CHECK(run.engine.ActiveCount() == 1);
  run.engine.Apply(ram.m.data(), kSize);
  CHECK(ram.r32(0x80340010) == 42);
  CHECK(ram.r32(0x80350004) == 99);
  CHECK(ram.r32(0x80350100) == 5);  // the store of ba, then overwritten through ba + 0x100
  CHECK(ram.r32(0x80360000) == 6);
}

void TestCodeWritesRefused() {
  Ram ram;
  Run run;
  run.engine.SetFixedCode({{0x00003100, 0x00200000}});  // stands for main.dol's code
  run.engine.Load(Parse(
      "[Gecko]\n$Patch code\n04100000 60000000\n"
      "$Insert asm\nC2100000 00000001\n60000000 00000000\n"
      "$Data ok\n04300000 00000001\n"
      "$Via pointer\n4A000000 80100000\n14000000 60000000\n"
      "$Loop\n60000002 00000000\n"
      "[Gecko_Enabled]\n$Patch code\n$Insert asm\n$Data ok\n$Via pointer\n$Loop\n"
      "[ActionReplay]\n$AR code\n04100000 60000000\n$AR master\nC4000000 0000FF00\n"
      "[ActionReplay_Enabled]\n$AR code\n$AR master\n"));
  CHECK(run.Logged(ChangesCodeLine("Patch code")));
  CHECK(run.Logged(ChangesCodeLine("Insert asm")));
  CHECK(run.Logged(ChangesCodeLine("AR code")));
  CHECK(run.Logged("[codes] Loop: Gecko code type 60 isn't supported"));
  CHECK(run.Logged("[codes] AR master: master codes"));
  CHECK(run.engine.ActiveCount() == 2);  // Data ok, Via pointer (its target is only known at run time)
  run.engine.Apply(ram.m.data(), kSize);
  run.engine.Apply(ram.m.data(), kSize);
  CHECK(ram.r32(0x80300000) == 1);
  CHECK(ram.r32(0x80100000) == 0);
  CHECK(run.Count(ChangesCodeLine("Via pointer")) == 1);  // once, not every field
}

void TestRelCode() {
  Ram ram;
  // One module on the OS list with an executable section at 0x80500000 (0x1000 bytes).
  ram.w32(0x800030C8, 0x80400000);
  ram.w32(0x80400000 + 0x04, 0);
  ram.w32(0x80400000 + 0x0C, 2);
  ram.w32(0x80400000 + 0x10, 0x80400100);
  ram.w32(0x80400100, 0x80500000 | 1);
  ram.w32(0x80400104, 0x1000);
  ram.w32(0x80400108, 0x80600000);  // data section
  ram.w32(0x8040010C, 0x1000);
  const auto ranges = LinkedRelCode(ram.m.data(), kSize);
  CHECK(ranges.size() == 1 && ranges[0].start == 0x00500000 && ranges[0].end == 0x00501000);
  Run run;
  run.engine.SetLinkedCode(LinkedRelCode);
  run.engine.Load(Parse("[Gecko]\n$Rel text\n04500010 60000000\n$Rel data\n04600010 00000001\n"
                        "[Gecko_Enabled]\n$Rel text\n$Rel data\n"));
  CHECK(run.engine.ActiveCount() == 2);  // a REL can come and go: checked at run time
  run.engine.Apply(ram.m.data(), kSize);
  CHECK(ram.r32(0x80500010) == 0);
  CHECK(ram.r32(0x80600010) == 1);
  CHECK(run.Logged(ChangesCodeLine("Rel text")));
}

void TestActionReplay() {
  Ram ram;
  ram.w32(0x80370000, 0x80380000);  // pointer
  ram.w32(0x80370010, 10);
  ram.w32(0x80370020, 3);
  Run run;
  run.engine.Load(Parse(
      "[ActionReplay]\n$AR\n"
      "00370100 00000241\n"   // 8-bit 0x41, 3 times
      "02370110 0001BEEF\n"   // 16-bit twice
      "04370120 CAFEF00D\n"   // 32-bit
      "44370000 12345678\n"   // pointer write, 32-bit: [[0x80370000]] = ...
      "84370010 00000005\n"   // add 32-bit: 10 + 5
      "0C370020 00000003\n"   // if [0x80370020] == 3 (32-bit, one line): true
      "04370130 00000001\n"
      "0C370020 00000004\n"   // if == 4: false, skip one line
      "04370134 00000001\n"
      "04370138 00000001\n"
      "00000000 84370140\n"   // fill and slide: 32-bit at 0x80370140 ...
      "00000007 00030001\n"   // value 7, 3 writes, address step 1 (x4), value step 0
      "[ActionReplay_Enabled]\n$AR\n"));
  CHECK(run.engine.ActiveCount() == 1);
  run.engine.Apply(ram.m.data(), kSize);
  CHECK(ram.r8(0x80370100) == 0x41 && ram.r8(0x80370102) == 0x41 && ram.r8(0x80370103) == 0);
  CHECK(ram.r16(0x80370110) == 0xBEEF && ram.r16(0x80370112) == 0xBEEF);
  CHECK(ram.r32(0x80370120) == 0xCAFEF00D);
  CHECK(ram.r32(0x80380000) == 0x12345678);
  CHECK(ram.r32(0x80370010) == 15);
  CHECK(ram.r32(0x80370130) == 1);
  CHECK(ram.r32(0x80370134) == 0);
  CHECK(ram.r32(0x80370138) == 1);
  CHECK(ram.r32(0x80370140) == 7 && ram.r32(0x80370144) == 7 && ram.r32(0x80370148) == 7 &&
        ram.r32(0x8037014C) == 0);
}

void TestDescribe() {
  Run a, b, c;
  a.engine.Load(Parse("[Gecko]\n$X\n04300000 00000001\n[Gecko_Enabled]\n$X\n"));
  b.engine.Load(Parse("[Gecko]\n$X\n04300000 00000002\n[Gecko_Enabled]\n$X\n"));
  c.engine.Load(Parse("[Gecko]\n$X\n04300000 00000001\n"));
  CHECK(!a.engine.Describe().empty());
  CHECK(a.engine.Describe() != b.engine.Describe());
  CHECK(c.engine.Describe().empty() && !c.engine.Any());
}

void TestWidescreenNameSkipped() {
  Run run;
  run.engine.Load(Parse("[Gecko]\n$16:9 Widescreen\n04300000 00000001\n[Gecko_Enabled]\n$16:9 Widescreen\n"));
  CHECK(!run.engine.Any());
}

}  // namespace

int main() {
  TestParse();
  TestGeckoWrites();
  TestGeckoConditionals();
  TestGeckoBaseAndPointer();
  TestCodeWritesRefused();
  TestRelCode();
  TestActionReplay();
  TestDescribe();
  TestWidescreenNameSkipped();
  std::printf("cheats_test: %d checks, %d failed\n", g_checks, g_failed);
  if (g_failed == 0)
    std::printf("cheats_test: %d checks OK\n", g_checks);
  return g_failed == 0 ? 0 : 1;
}
