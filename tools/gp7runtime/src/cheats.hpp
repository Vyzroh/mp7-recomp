#pragma once

// Player cheat codes: Gecko and Action Replay codes from the user's
// GameSettings/GP7E01.ini, in Dolphin's format and at Dolphin's location
// ({user}/GameSettings/GP7E01.ini: [Gecko], [Gecko_Enabled], [Gecko_Disabled],
// [ActionReplay], [ActionReplay_Enabled], [ActionReplay_Disabled]).
//
// Only codes that change game data are applied, once per VI field on the guest
// thread (NativeHost::OnField), Action Replay first and Gecko second, as Dolphin
// orders them. The recompiled game doesn't run the PowerPC code in RAM, so a code
// that changes code (Gecko C0/C2/C6/F2/F4, or any write into main.dol's code or a
// linked REL's executable sections) isn't applied; it is reported once and the
// rest keeps running.
//
// Differences from Dolphin's Gecko code handler: each code runs on its own with
// ba = po = 0x80000000 at its start (Dolphin runs all enabled codes as one list,
// so an unterminated code there leaks its state into the next one). Gecko
// registers, loops, gotos and subroutines (60-6E, 80-AE), the CC switch, CE and
// F6 aren't supported: such a code is reported and stays off.
//
// No dependency on the emulator core; the test (tests/cheats_test.cpp) runs the
// engine on a fake RAM.

#include <cstdint>
#include <functional>
#include <istream>
#include <string>
#include <vector>

namespace gp7::cheats {

struct Line {
  std::uint32_t address = 0;
  std::uint32_t data = 0;
};

enum class Kind { Gecko, ActionReplay };

struct Code {
  Kind kind = Kind::Gecko;
  std::string name;
  std::vector<Line> lines;
  bool enabled = false;
};

struct Range {
  std::uint32_t start = 0;  // physical (address & 0x1FFFFFFF)
  std::uint32_t end = 0;    // exclusive
};

// Reads the codes of a Dolphin game ini. Returns every code; `enabled` follows
// the _Enabled/_Disabled sections. Encrypted AR lines (XXXX-XXXX-XXXXX) are
// decrypted with Dolphin's decrypter (ARDecrypt.cpp). Problems go to `messages`.
std::vector<Code> ParseIni(std::istream &in, std::vector<std::string> *messages);

// The executable sections of the RELs on the guest's module list
// (OSModuleInfo list at 0x800030C8, section entries with bit 0 = executable),
// as physical ranges. Bounded against loops and bad pointers.
std::vector<Range> LinkedRelCode(const std::uint8_t *ram, std::uint32_t ram_size);

class Engine {
public:
  using Log = std::function<void(const std::string &)>;
  // Code ranges whose bytes the game must never see changed: main.dol's
  // recompiled code (fixed) and a callback for the code linked at the moment
  // (the RELs; called once per field while a code is active).
  void SetFixedCode(std::vector<Range> ranges) { m_fixed = std::move(ranges); }
  void SetLinkedCode(std::function<std::vector<Range>(const std::uint8_t *, std::uint32_t)> fn) {
    m_linked_fn = std::move(fn);
  }
  void SetLog(Log log) { m_log = std::move(log); }

  // Takes the enabled codes, checks each for code types the host can't run and
  // for fixed writes into code, and keeps the rest. Logs a line per code.
  void Load(const std::vector<Code> &codes);
  // Applies the active codes to MEM1 (big-endian bytes). Once per VI field.
  void Apply(std::uint8_t *ram, std::uint32_t ram_size);

  bool Any() const { return !m_active.empty(); }
  std::size_t ActiveCount() const { return m_active.size(); }
  // The active codes (kind, name, lines) as text, for the netplay fingerprint.
  std::string Describe() const;
  // Names of the codes that were turned off (unsupported or writing to code).
  const std::vector<std::string> &Refused() const { return m_refused; }

private:
  struct Active {
    Code code;
    bool off = false;  // turned off while running (a write landed in code)
  };
  enum class Result { Ok, End, Off };
  Result RunGecko(Active &a);
  Result RunAr(Active &a);
  bool IsCode(std::uint32_t address, std::uint32_t length) const;
  bool Write(Active &a, std::uint32_t address, std::uint32_t value, int bytes);
  std::uint32_t Read(std::uint32_t address, int bytes) const;
  void Refuse(Active &a, const std::string &why);
  void Say(const std::string &line) const;

  std::vector<Active> m_active;
  std::vector<std::string> m_refused;
  std::vector<Range> m_fixed, m_linked;
  std::function<std::vector<Range>(const std::uint8_t *, std::uint32_t)> m_linked_fn;
  Log m_log;
  std::uint8_t *m_ram = nullptr;
  std::uint32_t m_ram_size = 0;
};

// The line every code that changes game code gets (once per code).
std::string ChangesCodeLine(const std::string &name);

}  // namespace gp7::cheats
