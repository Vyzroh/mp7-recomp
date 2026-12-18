#include "cheats.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <sstream>

#ifndef GP7_CHEATS_NO_AR_DECRYPT
#include "Core/Cheats/ARDecrypt.h"
#endif

namespace gp7::cheats {
namespace {

constexpr std::uint32_t kPhysMask = 0x1FFFFFFFu;
constexpr std::uint32_t kDefaultBase = 0x80000000u;

std::string Trim(const std::string &s) {
  const auto first = s.find_first_not_of(" \t\r\n");
  if (first == std::string::npos)
    return {};
  const auto last = s.find_last_not_of(" \t\r\n");
  return s.substr(first, last - first + 1);
}

bool ParseHex(const std::string &s, std::uint32_t *out) {
  if (s.empty() || s.size() > 8)
    return false;
  std::uint32_t v = 0;
  for (char c : s) {
    v <<= 4;
    if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
    else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
    else return false;
  }
  *out = v;
  return true;
}

// "XXXXXXXX YYYYYYYY" (Gecko and decrypted AR).
bool ParseLine(const std::string &line, Line *out) {
  std::istringstream ss(line);
  std::string a, d;
  if (!(ss >> a >> d))
    return false;
  return ParseHex(a, &out->address) && ParseHex(d, &out->data);
}

// "XXXX-XXXX-XXXXX" (encrypted AR), without the dashes.
bool ParseEncrypted(const std::string &line, std::string *out) {
  if (line.size() != 15 || line[4] != '-' || line[9] != '-')
    return false;
  *out = line.substr(0, 4) + line.substr(5, 4) + line.substr(10, 5);
  return true;
}

}  // namespace

std::string ChangesCodeLine(const std::string &name) {
  return "[codes] " + name + ": changes game code, not supported in the recompiled version";
}

std::vector<Code> ParseIni(std::istream &in, std::vector<std::string> *messages) {
  std::vector<Code> codes;
  std::map<std::string, std::vector<std::string>> sections;
  std::string section;
  for (std::string raw; std::getline(in, raw);) {
    const std::string line = Trim(raw);
    if (line.size() >= 2 && line.front() == '[' && line.back() == ']') {
      section = line.substr(1, line.size() - 2);
      sections[section];
      continue;
    }
    if (!section.empty() && !line.empty())
      sections[section].push_back(line);
  }

  const auto say = [messages](const std::string &m) {
    if (messages)
      messages->push_back(m);
  };

  // [Gecko]: "$Name [creator]" (or "+$Name", enabled in place), "*notes", code lines.
  {
    Code cur;
    cur.kind = Kind::Gecko;
    const auto flush = [&] {
      if (!cur.name.empty())
        codes.push_back(cur);
      cur = Code{};
      cur.kind = Kind::Gecko;
    };
    for (const std::string &line : sections["Gecko"]) {
      if (line[0] == '#' || line[0] == '*')
        continue;
      if (line[0] == '$' || (line[0] == '+' && line.size() > 1 && line[1] == '$')) {
        flush();
        const bool plus = line[0] == '+';
        std::string name = line.substr(plus ? 2 : 1);
        if (const auto bracket = name.find('['); bracket != std::string::npos)
          name.resize(bracket);
        cur.name = Trim(name);
        cur.enabled = plus;
        continue;
      }
      Line l;
      if (ParseLine(line, &l))
        cur.lines.push_back(l);
      else if (!cur.name.empty())
        say("[codes] " + cur.name + ": line '" + line + "' isn't a code line; ignored");
    }
    flush();
  }

  // [ActionReplay]: "$Name", then decrypted or encrypted lines.
  {
    Code cur;
    cur.kind = Kind::ActionReplay;
    std::vector<std::string> encrypted;
    const auto flush = [&] {
#ifndef GP7_CHEATS_NO_AR_DECRYPT
      if (!encrypted.empty()) {
        std::vector<ActionReplay::AREntry> ops;
        ActionReplay::DecryptARCode(encrypted, &ops);
        if (ops.empty())
          say("[codes] " + cur.name + ": the encrypted code doesn't decrypt; it stays off");
        for (const auto &op : ops)
          cur.lines.push_back({op.cmd_addr, op.value});
        if (ops.empty())
          cur.lines.clear();
      }
#else
      if (!encrypted.empty()) {
        say("[codes] " + cur.name + ": encrypted codes aren't supported in this build");
        cur.lines.clear();
      }
#endif
      if (!cur.name.empty() && !cur.lines.empty())
        codes.push_back(cur);
      encrypted.clear();
      cur = Code{};
      cur.kind = Kind::ActionReplay;
    };
    for (const std::string &line : sections["ActionReplay"]) {
      if (line[0] == '#')
        continue;
      if (line[0] == '$') {
        flush();
        cur.name = Trim(line.substr(1));
        continue;
      }
      Line l;
      std::string enc;
      if (ParseLine(line, &l))
        cur.lines.push_back(l);
      else if (ParseEncrypted(line, &enc))
        encrypted.push_back(enc);
      else if (!cur.name.empty())
        say("[codes] " + cur.name + ": line '" + line + "' isn't an Action Replay line; ignored");
    }
    flush();
  }

  // _Enabled then _Disabled, matched by name, as Dolphin's ReadEnabledAndDisabled.
  const auto mark = [&](const char *sec, Kind kind, bool enabled) {
    for (const std::string &line : sections[sec]) {
      if (line[0] != '$')
        continue;
      const std::string name = Trim(line.substr(1));
      for (Code &c : codes)
        if (c.kind == kind && c.name == name)
          c.enabled = enabled;
    }
  };
  mark("Gecko_Enabled", Kind::Gecko, true);
  mark("Gecko_Disabled", Kind::Gecko, false);
  mark("ActionReplay_Enabled", Kind::ActionReplay, true);
  mark("ActionReplay_Disabled", Kind::ActionReplay, false);
  return codes;
}

namespace {

std::uint32_t Rd32(const std::uint8_t *ram, std::uint32_t size, std::uint32_t address) {
  const std::uint32_t p = address & kPhysMask;
  if (p >= size || size - p < 4)
    return 0;
  return (std::uint32_t(ram[p]) << 24) | (std::uint32_t(ram[p + 1]) << 16) | (std::uint32_t(ram[p + 2]) << 8) |
         ram[p + 3];
}

bool InMem1(std::uint32_t address, std::uint32_t size) {
  // Cached (0x80) and uncached (0xC0) views of MEM1.
  const std::uint32_t seg = address >> 28;
  return (seg == 0x8 || seg == 0xC) && (address & kPhysMask) < size;
}

}  // namespace

std::vector<Range> LinkedRelCode(const std::uint8_t *ram, std::uint32_t ram_size) {
  std::vector<Range> out;
  if (!ram || ram_size < 0x3100)
    return out;
  std::uint32_t module = Rd32(ram, ram_size, 0x800030C8u);  // OSModuleList head
  for (int guard = 0; module != 0 && guard < 512; ++guard) {
    if (!InMem1(module, ram_size))
      break;
    const std::uint32_t num_sections = Rd32(ram, ram_size, module + 0x0C);
    const std::uint32_t table = Rd32(ram, ram_size, module + 0x10);
    if (num_sections < 64 && InMem1(table, ram_size)) {
      for (std::uint32_t i = 0; i < num_sections; ++i) {
        const std::uint32_t offset = Rd32(ram, ram_size, table + i * 8);
        const std::uint32_t size = Rd32(ram, ram_size, table + i * 8 + 4);
        if ((offset & 1u) == 0 || size == 0)
          continue;
        const std::uint32_t start = offset & ~1u;
        if (!InMem1(start, ram_size))
          continue;  // not relocated yet (still an offset)
        const std::uint32_t p = start & kPhysMask;
        out.push_back({p, p + std::min(size, ram_size - p)});
      }
    }
    module = Rd32(ram, ram_size, module + 0x04);  // link.next
  }
  return out;
}

void Engine::Say(const std::string &line) const {
  if (m_log)
    m_log(line);
  else
    std::fprintf(stderr, "%s\n", line.c_str());
}

void Engine::Refuse(Active &a, const std::string &why) {
  if (a.off)
    return;
  a.off = true;
  m_refused.push_back(a.code.name);
  Say(why);
}

bool Engine::IsCode(std::uint32_t address, std::uint32_t length) const {
  const std::uint32_t p = address & kPhysMask;
  const std::uint32_t e = p + length;
  const auto hit = [p, e](const Range &r) { return p < r.end && e > r.start; };
  return std::any_of(m_fixed.begin(), m_fixed.end(), hit) || std::any_of(m_linked.begin(), m_linked.end(), hit);
}

std::uint32_t Engine::Read(std::uint32_t address, int bytes) const {
  if (!InMem1(address, m_ram_size))
    return 0;
  const std::uint32_t p = address & kPhysMask;
  if (m_ram_size - p < static_cast<std::uint32_t>(bytes))
    return 0;
  std::uint32_t v = 0;
  for (int i = 0; i < bytes; ++i)
    v = (v << 8) | m_ram[p + i];
  return v;
}

// A write outside MEM1 is dropped (as Dolphin drops a write to unmapped memory).
// A write into code turns the code off.
bool Engine::Write(Active &a, std::uint32_t address, std::uint32_t value, int bytes) {
  if (!InMem1(address, m_ram_size))
    return true;
  if (IsCode(address, static_cast<std::uint32_t>(bytes))) {
    Refuse(a, ChangesCodeLine(a.code.name));
    return false;
  }
  const std::uint32_t p = address & kPhysMask;
  if (m_ram_size - p < static_cast<std::uint32_t>(bytes))
    return true;
  for (int i = bytes - 1; i >= 0; --i) {
    m_ram[p + i] = static_cast<std::uint8_t>(value);
    value >>= 8;
  }
  return true;
}

void Engine::Load(const std::vector<Code> &codes) {
  m_active.clear();
  m_refused.clear();
  for (const Code &code : codes) {
    if (!code.enabled)
      continue;
    Active a{code};
    const char *kind = code.kind == Kind::Gecko ? "Gecko" : "Action Replay";
    if (code.kind == Kind::Gecko && code.name == "16:9 Widescreen") {
      // The runner wrote this line into users' files; 16:9 comes from the aspect setting.
      Say("[codes] 16:9 Widescreen: set by aspect_ratio=16:9, not by the code; skipped");
      continue;
    }
    std::string why;
    if (code.kind == Kind::Gecko) {
      // Code types the host doesn't run, and fixed-address writes into code.
      bool base_known = true;
      for (std::size_t i = 0; i < code.lines.size() && why.empty(); ++i) {
        const Line &l = code.lines[i];
        const std::uint32_t cc = l.address >> 24;
        const std::uint32_t t = cc & 0xFE;
        if (t <= 0x0E) {
          if (base_known) {
            const std::uint32_t target = kDefaultBase + (l.address & 0x01FFFFFF);
            std::uint32_t len = 4;
            if (t == 0x00) len = (l.data >> 16) + 1;
            else if (t == 0x02) len = ((l.data >> 16) + 1) * 2;
            else if (t == 0x06) len = l.data;
            else if (t == 0x08) len = 4;
            if (IsCode(target, std::max<std::uint32_t>(len, 1)))
              why = ChangesCodeLine(code.name);
          }
          if (t == 0x06) i += (l.data + 7) / 8;
          else if (t == 0x08) i += 1;
          else if (t > 0x08) why = "[codes] " + code.name + ": Gecko code type " + std::to_string(t) + " is unknown; the code stays off";
        } else if (t >= 0x10 && t <= 0x1E) {
          if (t == 0x16) i += (l.data + 7) / 8;
          else if (t == 0x18) i += 1;
          else if (t > 0x18) why = "[codes] " + code.name + ": unknown Gecko code type; the code stays off";
        } else if (t >= 0x20 && t <= 0x3E) {
        } else if (t == 0x40 || t == 0x42 || t == 0x44 || t == 0x48 || t == 0x4A || t == 0x4C) {
          base_known = false;
          const std::uint32_t y = (l.address >> 16) & 0xF, z = (l.address >> 12) & 0xF;
          if (y > 1 || z != 0)
            why = "[codes] " + code.name + ": Gecko register addressing isn't supported; the code stays off";
        } else if (t == 0xC0 || t == 0xC2 || t == 0xC4 || t == 0xC6 || t == 0xF2 || t == 0xF4 || t == 0x46 ||
                   t == 0x4E) {
          why = ChangesCodeLine(code.name);
        } else if (t == 0xE0 || t == 0xE2 || t == 0xF0) {
          if (t == 0xE0 || t == 0xE2)
            base_known = base_known && (l.data == 0);
        } else {
          char hex[8];
          std::snprintf(hex, sizeof(hex), "%02X", static_cast<unsigned>(t));
          why = "[codes] " + code.name + ": Gecko code type " + hex + " isn't supported; the code stays off";
        }
      }
    } else {
      bool operand = false;  // the line after a fill-and-slide or memory-copy zero code
      for (const Line &l : code.lines) {
        if (operand) {
          operand = false;
          continue;
        }
        if (l.address == 0) {
          operand = (l.data >> 29) == 4;
          continue;
        }
        if (l.address >= 0x2000 && l.address < 0x3000) {
          why = "[codes] " + code.name + ": changes the Action Replay itself; the code stays off";
          break;
        }
        const std::uint32_t type = (l.address >> 27) & 7, subtype = l.address >> 30, size = (l.address >> 25) & 3;
        if (type == 0 && subtype == 3) {
          why = "[codes] " + code.name + ": master codes aren't needed and aren't supported; the code stays off";
          break;
        }
        if (type == 0 && subtype == 0) {
          const std::uint32_t target = (l.address & 0x01FFFFFF) | 0x80000000u;
          const std::uint32_t len = size == 0 ? (l.data >> 8) + 1 : size == 1 ? ((l.data >> 16) + 1) * 2 : 4;
          if (IsCode(target, len)) {
            why = ChangesCodeLine(code.name);
            break;
          }
        }
      }
    }
    if (!why.empty()) {
      m_refused.push_back(code.name);
      Say(why);
      continue;
    }
    Say(std::string("[codes] ") + code.name + ": " + kind + " code on (" + std::to_string(code.lines.size()) +
        " lines)");
    m_active.push_back(std::move(a));
  }
}

std::string Engine::Describe() const {
  std::string text;
  char line[32];
  for (const Active &a : m_active) {
    text += a.code.kind == Kind::Gecko ? "gecko " : "ar ";
    text += a.code.name + "\n";
    for (const Line &l : a.code.lines) {
      std::snprintf(line, sizeof(line), "%08X %08X\n", l.address, l.data);
      text += line;
    }
  }
  return text;
}

void Engine::Apply(std::uint8_t *ram, std::uint32_t ram_size) {
  if (m_active.empty())
    return;
  m_ram = ram;
  m_ram_size = ram_size;
  if (m_linked_fn)
    m_linked = m_linked_fn(ram, ram_size);
  for (int pass = 0; pass < 2; ++pass) {
    const Kind kind = pass == 0 ? Kind::ActionReplay : Kind::Gecko;
    for (Active &a : m_active) {
      if (a.off || a.code.kind != kind)
        continue;
      if (kind == Kind::Gecko)
        RunGecko(a);
      else
        RunAr(a);
    }
  }
}

// Gecko code types (the data subset). `cc` is the first byte; bit 0 is bit 24 of
// the address and bit 4 picks po instead of ba.
Engine::Result Engine::RunGecko(Active &a) {
  std::uint32_t ba = kDefaultBase, po = kDefaultBase;
  std::vector<bool> levels;  // true: this if's condition holds
  const auto executing = [&levels] { return std::all_of(levels.begin(), levels.end(), [](bool b) { return b; }); };
  const auto pop = [&levels](std::uint32_t n) {
    while (n-- && !levels.empty())
      levels.pop_back();
  };
  const std::vector<Line> &lines = a.code.lines;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::uint32_t A = lines[i].address, D = lines[i].data;
    const std::uint32_t cc = A >> 24;
    const std::uint32_t t = cc & 0xEE;  // without the po bit and address bit 24
    const std::uint32_t base = (cc & 0x10) ? po : ba;
    const std::uint32_t offset = A & 0x01FFFFFF;
    if (cc < 0x20) {
      const bool run = executing();
      const std::uint32_t target = base + offset;
      switch (t) {
      case 0x00:
        for (std::uint32_t n = 0; run && n <= (D >> 16); ++n)
          if (!Write(a, target + n, D & 0xFF, 1)) return Result::Off;
        break;
      case 0x02:
        for (std::uint32_t n = 0; run && n <= (D >> 16); ++n)
          if (!Write(a, target + n * 2, D & 0xFFFF, 2)) return Result::Off;
        break;
      case 0x04:
        if (run && !Write(a, target, D, 4)) return Result::Off;
        break;
      case 0x06: {
        const std::uint32_t count = D;
        for (std::uint32_t n = 0; run && n < count; ++n) {
          const std::size_t li = i + 1 + n / 8;
          if (li >= lines.size()) break;
          const std::uint32_t word = (n % 8) < 4 ? lines[li].address : lines[li].data;
          const std::uint32_t byte = (word >> (8 * (3 - (n % 4)))) & 0xFF;
          if (!Write(a, target + n, byte, 1)) return Result::Off;
        }
        i += (count + 7) / 8;
        break;
      }
      case 0x08: {
        if (i + 1 >= lines.size()) return Result::End;
        const std::uint32_t A2 = lines[i + 1].address, D2 = lines[i + 1].data;
        ++i;
        if (!run) break;
        const std::uint32_t size = A2 >> 28, count = ((A2 >> 16) & 0xFFF) + 1, step = A2 & 0xFFFF;
        const int bytes = size == 0 ? 1 : size == 1 ? 2 : 4;
        std::uint32_t address = target, value = D;
        for (std::uint32_t n = 0; n < count; ++n) {
          if (!Write(a, address, bytes == 4 ? value : value & ((1u << (8 * bytes)) - 1), bytes)) return Result::Off;
          address += step;
          value += D2;
        }
        break;
      }
      default:
        return Result::End;  // refused at Load
      }
      continue;
    }
    if (cc < 0x40) {
      // 20-2E: if; address bit 0 set means "endif, then if".
      if (A & 1)
        pop(1);
      const std::uint32_t at = base + (offset & ~1u);
      bool cond;
      if (t < 0x28) {
        const std::uint32_t v = Read(at, 4);
        cond = t == 0x20 ? v == D : t == 0x22 ? v != D : t == 0x24 ? v > D : v < D;
      } else {
        const std::uint32_t v = Read(at, 2) & ~(D >> 16) & 0xFFFF, want = D & 0xFFFF;
        cond = t == 0x28 ? v == want : t == 0x2A ? v != want : t == 0x2C ? v > want : v < want;
      }
      levels.push_back(cond);
      continue;
    }
    if (cc < 0x50) {
      if (!executing())
        continue;
      const bool to_po = cc >= 0x48;
      std::uint32_t &reg = to_po ? po : ba;
      const std::uint32_t op = cc & 0xF6;  // 40 42 44 (or 48 4A 4C -> 40 42 44)
      const std::uint32_t T = (A >> 20) & 0xF, Y = (A >> 16) & 0xF;
      std::uint32_t address = D + (Y == 1 ? reg : 0);
      if (op == 0x40) {
        const std::uint32_t v = Read(address, 4);
        reg = T == 1 ? reg + v : v;
      } else if (op == 0x42) {
        reg = T == 1 ? reg + address : address;
      } else if (op == 0x44) {
        if (!Write(a, address, reg, 4)) return Result::Off;
      }
      continue;
    }
    if (cc == 0xE0) {
      levels.clear();
      if (D >> 16) ba = D & 0xFFFF0000u;
      if (D & 0xFFFF) po = D << 16;
      continue;
    }
    if (cc == 0xE2) {
      const bool is_else = ((A >> 20) & 0xF) == 1;
      pop(A & 0xFF);
      if (is_else && !levels.empty())
        levels.back() = !levels.back();
      if (D >> 16) ba = D & 0xFFFF0000u;
      if (D & 0xFFFF) po = D << 16;
      continue;
    }
    return Result::End;  // F0 (end of codes); others were refused at Load
  }
  return Result::Ok;
}

// Action Replay, the way Dolphin's ActionReplay.cpp runs it (RunCodeLocked).
Engine::Result Engine::RunAr(Active &a) {
  bool fill_slide = false, mem_copy = false;
  int skip = 0;
  std::uint32_t val_last = 0;
  for (const Line &l : a.code.lines) {
    const std::uint32_t addr = l.address, data = l.data;
    const std::uint32_t gc = (addr & 0x01FFFFFF) | 0x80000000u;
    const std::uint32_t size = (addr >> 25) & 3, type = (addr >> 27) & 7, subtype = addr >> 30;
    if (skip) {
      if (skip > 0) --skip;
      else if (skip == -3) return Result::Ok;
      else if (skip == -2 && addr == 0 && data == 0x40000000) skip = 0;
      continue;
    }
    if (fill_slide) {
      fill_slide = false;
      const std::uint32_t dst = (val_last & 0x01FFFFFF) | 0x80000000u;
      const std::uint32_t vsize = (val_last >> 25) & 3;
      const auto addr_incr = static_cast<std::int16_t>(data & 0xFFFF);
      const auto val_incr = static_cast<std::int8_t>(data >> 24);
      const std::uint32_t count = (data >> 16) & 0xFF;
      std::uint32_t val = addr, cur = dst;
      const int bytes = vsize == 0 ? 1 : vsize == 1 ? 2 : 4;
      if (vsize == 3) { Refuse(a, "[codes] " + a.code.name + ": bad fill and slide; the code is off"); return Result::Off; }
      for (std::uint32_t n = 0; n < count; ++n) {
        if (!Write(a, cur, bytes == 4 ? val : val & ((1u << (8 * bytes)) - 1), bytes)) return Result::Off;
        cur += static_cast<std::uint32_t>(addr_incr * bytes);
        val += static_cast<std::uint32_t>(val_incr);
      }
      continue;
    }
    if (mem_copy) {
      mem_copy = false;
      const std::uint32_t dst = val_last & ~0x06000000u, src = gc, n = data & 0x7FFF;
      if (data & 0xFF0000) { Refuse(a, "[codes] " + a.code.name + ": bad memory copy; the code is off"); return Result::Off; }
      std::uint32_t d = dst, s = src;
      if (data >> 24) { d = Read(dst, 4); s = Read(src, 4); }
      for (std::uint32_t k = 0; k < (n & 0xFF); ++k)  // Dolphin keeps the count in a u8
        if (!Write(a, d + k, Read(s + k, 1), 1)) return Result::Off;
      continue;
    }
    if (addr == 0) {
      const std::uint32_t z = data >> 29;
      if (z == 0) return Result::Ok;  // end of codes
      if (z == 2) continue;           // normal execution (and endif lines)
      if (z == 4) {
        ((data >> 25) & 3) == 3 ? mem_copy = true : fill_slide = true;
        val_last = data;
        continue;
      }
      Refuse(a, "[codes] " + a.code.name + ": Action Replay zero code " + std::to_string(z) + " isn't supported; the code is off");
      return Result::Off;
    }
    if (type == 0) {
      if (subtype == 0) {
        if (size == 0) {
          for (std::uint32_t n = 0; n <= (data >> 8); ++n)
            if (!Write(a, gc + n, data & 0xFF, 1)) return Result::Off;
        } else if (size == 1) {
          for (std::uint32_t n = 0; n <= (data >> 16); ++n)
            if (!Write(a, gc + n * 2, data & 0xFFFF, 2)) return Result::Off;
        } else if (!Write(a, gc, data, 4)) {
          return Result::Off;
        }
      } else if (subtype == 1) {
        const std::uint32_t ptr = Read(gc, 4);
        if (size == 0) { if (!Write(a, ptr + (data >> 8), data & 0xFF, 1)) return Result::Off; }
        else if (size == 1) { if (!Write(a, ptr + ((data >> 16) << 1), data & 0xFFFF, 2)) return Result::Off; }
        else if (!Write(a, ptr, data, 4)) return Result::Off;
      } else if (subtype == 2) {
        if (size == 0) { if (!Write(a, gc, (Read(gc, 1) + data) & 0xFF, 1)) return Result::Off; }
        else if (size == 1) { if (!Write(a, gc, (Read(gc, 2) + data) & 0xFFFF, 2)) return Result::Off; }
        else if (size == 2) { if (!Write(a, gc, Read(gc, 4) + data, 4)) return Result::Off; }
        else {
          float f;
          const std::uint32_t raw = Read(gc, 4);
          std::memcpy(&f, &raw, 4);
          f += static_cast<float>(data);
          std::uint32_t out;
          std::memcpy(&out, &f, 4);
          if (!Write(a, gc, out, 4)) return Result::Off;
        }
      } else {
        return Result::Off;  // master code, refused at Load
      }
      continue;
    }
    // Conditionals.
    std::uint32_t v, want;
    if (size == 0) { v = Read(gc, 1); want = data & 0xFF; }
    else if (size == 1) { v = Read(gc, 2); want = data & 0xFFFF; }
    else { v = Read(gc, 4); want = data; }
    bool ok;
    switch (type) {
    case 1: ok = v == want; break;
    case 2: ok = v != want; break;
    case 3: ok = static_cast<std::int32_t>(v) < static_cast<std::int32_t>(want); break;
    case 4: ok = static_cast<std::int32_t>(v) > static_cast<std::int32_t>(want); break;
    case 5: ok = v < want; break;
    case 6: ok = v > want; break;
    default: ok = (v & want) != 0; break;
    }
    if (!ok)
      skip = subtype <= 1 ? static_cast<int>(subtype) + 1 : -static_cast<int>(subtype);
  }
  return Result::Ok;
}

}  // namespace gp7::cheats
