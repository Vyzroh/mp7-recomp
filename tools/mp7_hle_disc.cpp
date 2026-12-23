// The disc: files come straight from the extracted game.
//
// This replaces the lowest layer of the library (DVDLow...), which gives the
// drive one command at a time and gets an interrupt when it's done. The layers
// above, with their queue and priorities, stay recompiled code.
#include "mp7_dvd_math.hpp"
#include "mp7_hle.hpp"
#include "mp7_region.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>

namespace mp7::hle {
namespace {

namespace fs = std::filesystem;
std::function<void(const char *)> s_rel_prefetch;

bool IsRelFilename(const std::string &name) {
  if (name.size() < 4)
    return false;
  const auto lower = [](char c) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  };
  const std::size_t n = name.size();
  return name[n - 4] == '.' && lower(name[n - 3]) == 'r' && lower(name[n - 2]) == 'e' &&
         lower(name[n - 1]) == 'l';
}

// The library's variables (from r13) and __DVDInterruptHandler continuation.
Region::Disc s_disc = ActiveRegion().disc;
constexpr u32 kHandlerFrame = 752;
constexpr u32 kTransferComplete = 1, kBreak = 8;

constexpr u32 kFstAddress = 0x80000038;
constexpr u64 kDriveBuffer = 1024 * 1024;

struct DiscFile {
  u64 offset;
  u64 size;
  fs::path path;
};

// The game addresses the disc by offset, so this needs the file table that the
// game itself uses.
class Disc {
public:
  std::future<std::vector<u8>> Read(CPUState *cpu, u64 offset, u32 length) {
    LoadTable(cpu);
    std::vector<DiscFile> parts;
    auto file = std::upper_bound(m_files.begin(), m_files.end(), offset,
                                 [](u64 value, const DiscFile &f) { return value < f.offset; });
    if (file != m_files.begin())
      --file;
    for (; file != m_files.end() && file->offset < offset + length; ++file) {
      if (file->offset + file->size > offset) {
        if (s_rel_prefetch) {
          const std::string fname = file->path.filename().string();
          if (IsRelFilename(fname))
            s_rel_prefetch(fname.c_str());
        }
        parts.push_back(*file);
      }
    }
    return std::async(std::launch::async, ReadParts, std::move(parts), offset, length);
  }
  void Forget() { m_files.clear(); }

private:
  static std::vector<u8> ReadParts(std::vector<DiscFile> parts, u64 offset, u32 length) {
    std::vector<u8> data(length);
    if (parts.empty())
      std::cerr << "disc: nothing at offset 0x" << std::hex << offset << std::dec << '\n';
    for (const DiscFile &part : parts) {
      const u64 start = std::max(offset, part.offset);
      const u64 end = std::min(offset + length, part.offset + part.size);
      std::ifstream file(part.path, std::ios::binary);
      file.seekg(static_cast<std::streamoff>(start - part.offset));
      file.read(reinterpret_cast<char *>(data.data() + (start - offset)),
                static_cast<std::streamsize>(end - start));
      if (!file)
        std::cerr << "disc: can't read " << part.path.string() << '\n';
    }
    return data;
  }

  void LoadTable(CPUState *cpu) {
    if (!m_files.empty())
      return;
    const fs::path root = GetOptions().game_root;
    const auto add = [this](u64 offset, const fs::path &path) {
      std::error_code error;
      const u64 size = fs::file_size(path, error);
      if (!error)
        m_files.push_back({offset, size, path});
    };
    add(0, root / "sys" / "boot.bin");
    add(0x440, root / "sys" / "bi2.bin");
    add(0x2440, root / "sys" / "apploader.img");

    const u32 table = Read32(cpu, kFstAddress);
    const u32 count = Read32(cpu, table + 8);
    const u32 names = table + count * 12;
    std::vector<std::pair<u32, fs::path>> folders{{count, root / "files"}};
    for (u32 i = 1; i < count && Pointer(cpu, table + i * 12, 12); ++i) {
      while (folders.size() > 1 && i >= folders.back().first)
        folders.pop_back();
      const u32 entry = table + i * 12;
      std::string name;
      for (u32 a = names + (Read32(cpu, entry) & 0xFFFFFFu); const u8 c = Read8(cpu, a); ++a)
        name += static_cast<char>(c);
      const fs::path path = folders.back().second / name;
      if (Read8(cpu, entry))
        folders.emplace_back(Read32(cpu, entry + 8), path);
      else if (const u32 size = Read32(cpu, entry + 8))
        m_files.push_back({Read32(cpu, entry + 4), size, path});
    }
    std::stable_sort(m_files.begin(), m_files.end(), [](const DiscFile &a, const DiscFile &b) {
      return a.offset < b.offset;
    });
  }

  std::vector<DiscFile> m_files;  // by offset
};

struct Drive {
  Disc disc;
  int event = -1;
  bool busy = false;  // a command runs
  bool done = false;  // the game hasn't handled its interrupt yet
  u32 address = 0;
  std::future<std::vector<u8>> data;  // only for reads
  bool has_pending_bytes = false;     // resolved from `data` for save states
  std::vector<u8> pending_bytes;
  // For the time a real drive needs.
  u64 last_end = 0;
  u64 last_end_ticks = 0;
};
Drive s_drive;

void OnCommandDone(Host &host) {
  if (!s_drive.busy)
    return;  // cancelled
  if (s_drive.has_pending_bytes) {
    if (s_drive.address <= host.RamSize() &&
        s_drive.pending_bytes.size() <= host.RamSize() - s_drive.address)
      std::memcpy(host.Ram() + s_drive.address, s_drive.pending_bytes.data(),
                  s_drive.pending_bytes.size());
    else
      std::cerr << "disc: bad address 0x" << std::hex << s_drive.address << std::dec << '\n';
    s_drive.pending_bytes.clear();
    s_drive.has_pending_bytes = false;
  } else if (s_drive.data.valid()) {
    const std::vector<u8> data = s_drive.data.get();
    if (s_drive.address <= host.RamSize() && data.size() <= host.RamSize() - s_drive.address)
      std::memcpy(host.Ram() + s_drive.address, data.data(), data.size());
    else
      std::cerr << "disc: bad address 0x" << std::hex << s_drive.address << std::dec << '\n';
  }
  s_drive.busy = false;
  s_drive.done = true;
  host.SetInterrupt(host::Interrupt::DI, true);
}

void Cancel(Host &host) {
  s_drive.busy = false;
  if (s_drive.event >= 0)
    host.RemoveEvent(s_drive.event);
  if (s_drive.data.valid())
    s_drive.data.get();
  s_drive.pending_bytes.clear();
  s_drive.has_pending_bytes = false;
  if (s_drive.done) {
    s_drive.done = false;
    host.SetInterrupt(host::Interrupt::DI, false);
  }
}

// Every command ends with an interrupt; the callback is called from there.
bool Start(Host &host, CPUState *cpu, u32 callback, double seconds) {
  if (s_drive.event < 0)
    s_drive.event = host.RegisterEvent("MP7Disc", OnCommandDone);
  Write32(cpu, Small(cpu, s_disc.stop_at_next_interrupt), 0);
  Write32(cpu, Small(cpu, s_disc.callback), callback);
  s_drive.busy = true;
  host.ScheduleEvent(s_drive.event, static_cast<s64>(seconds * host.TicksPerSecond()));
  cpu->gpr[3] = 1;
  return true;
}

constexpr double kCommandTime = 0.0003;

// Time that the console's drive needs. While nothing is read, it reads ahead.
double ReadTime(Host &host, u64 offset, u32 length) {
  const double ticks_per_second = host.TicksPerSecond();
  const double now = host.Ticks() / ticks_per_second;
  const double idle = now - s_drive.last_end_ticks / ticks_per_second;
  const bool ahead = offset >= s_drive.last_end && offset - s_drive.last_end < kDriveBuffer;
  double time;
  if (ahead) {
    time = dvd_math::RawReadTime(s_drive.last_end, offset + length - s_drive.last_end) - idle;
  } else {
    time = dvd_math::SeekTime(s_drive.last_end, offset);
    time += dvd_math::RotationalLatency(offset, now + time);
    time += dvd_math::RawReadTime(offset, length);
  }
  // Even buffered data has to get to the console.
  return std::max(time, kCommandTime + length / (32.0 * 1024 * 1024));
}

// MP7_DISC_TRACE=<file>: one line per read, the same on every host, to compare runs.
std::ofstream *Trace() {
  static std::ofstream *const trace = [] () -> std::ofstream * {
    const char *path = std::getenv("MP7_DISC_TRACE");
    return path && *path ? new std::ofstream(path) : nullptr;
  }();
  return trace;
}

bool LowRead(Host &host, CPUState *cpu) {
  const u32 length = cpu->gpr[4];
  const u64 offset = cpu->gpr[5];
  if (std::ofstream *trace = Trace())
    *trace << std::hex << "read " << offset << ' ' << length << ' ' << cpu->gpr[3] << std::dec
           << std::endl;
  Cancel(host);
  // The list of files is in guest memory, so only the reading is done elsewhere.
  s_drive.address = cpu->gpr[3] & 0x3FFFFFFFu;
  s_drive.data = s_drive.disc.Read(cpu, offset, length);
  const double time = ReadTime(host, offset, length);
  s_drive.last_end = offset + length;
  s_drive.last_end_ticks = host.Ticks() + static_cast<u64>(time * host.TicksPerSecond());
  return Start(host, cpu, cpu->gpr[6], time);
}

bool LowReadDiskId(Host &host, CPUState *cpu) {
  Cancel(host);
  s_drive.disc.Forget();  // the game was started again
  s_drive.address = cpu->gpr[3] & 0x3FFFFFFFu;
  s_drive.data = s_drive.disc.Read(cpu, 0, 0x20);
  return Start(host, cpu, cpu->gpr[4], kCommandTime);
}

// Commands without a result that the game looks at. The audio track of a disc
// isn't used by this game.
template <int CallbackRegister>
bool LowNoResult(Host &host, CPUState *cpu) {
  Cancel(host);
  return Start(host, cpu, cpu->gpr[CallbackRegister], kCommandTime);
}

bool LowReset(Host &host, CPUState *) {
  Cancel(host);
  return false;
}

bool CheckDisk(Host &, CPUState *cpu) {
  cpu->gpr[3] = 1;
  return true;
}

// Does what the handler does after it read the drive's registers, then goes on
// in it: the rest switches to another context and calls the callback.
bool InterruptHandler(Host &host, CPUState *cpu) {
  if (!s_drive.done)
    return false;
  s_drive.done = false;
  host.SetInterrupt(host::Interrupt::DI, false);

  u32 cause = kTransferComplete;
  if (Read32(cpu, Small(cpu, s_disc.stop_at_next_interrupt)) && Read32(cpu, Small(cpu, s_disc.breaking)))
    cause |= kBreak;
  Write32(cpu, Small(cpu, s_disc.stop_at_next_interrupt), 0);
  Write32(cpu, Small(cpu, s_disc.last_command_was_read), 0);

  u32 *const gpr = cpu->gpr;
  Write32(cpu, gpr[1] + 4, cpu->lr);
  Write32(cpu, gpr[1] - kHandlerFrame, gpr[1]);
  gpr[1] -= kHandlerFrame;
  for (u32 i = 27; i < 32; ++i)
    Write32(cpu, gpr[1] + 732 + 4 * (i - 27), gpr[i]);
  gpr[28] = gpr[4];
  gpr[29] = cause;
  cpu->pc = s_disc.run_callback;
  return true;
}

} // namespace

void SetRelPrefetchCallback(std::function<void(const char *rel_name)> callback) {
  s_rel_prefetch = std::move(callback);
}

void AddDisc(Functions *functions) {
  s_disc = ActiveRegion().disc;
  if (host::CurrentPointer() && s_drive.event < 0)
    s_drive.event = host::Current().RegisterEvent("MP7Disc", OnCommandDone);
  functions->insert(functions->end(),
                    {{s_disc.dvd_interrupt_handler, InterruptHandler, "__DVDInterruptHandler"},
                     {s_disc.dvd_low_read, LowRead, "DVDLowRead"},
                     {s_disc.dvd_low_seek, LowNoResult<4>, "DVDLowSeek"},
                     {s_disc.dvd_low_read_disk_id, LowReadDiskId, "DVDLowReadDiskID"},
                     {s_disc.dvd_low_stop_motor, LowNoResult<3>, "DVDLowStopMotor"},
                     {s_disc.dvd_low_audio_stream, LowNoResult<6>, "DVDLowAudioStream"},
                     {s_disc.dvd_low_audio_buffer_config, LowNoResult<5>, "DVDLowAudioBufferConfig"},
                     {s_disc.dvd_low_reset, LowReset, "DVDLowReset"},
                     {s_disc.dvd_check_disk, CheckDisk, "DVDCheckDisk"}});
}

namespace {
void PushLe32(std::vector<u8> &out, u32 v) {
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFFu));
}
void PushLe64(std::vector<u8> &out, u64 v) {
  for (int i = 0; i < 8; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xFFu));
}
bool PopLe32(const u8 *d, std::size_t n, std::size_t &p, u32 &v) {
  if (p > n || 4 > n - p) return false;
  v = u32(d[p]) | (u32(d[p + 1]) << 8) | (u32(d[p + 2]) << 16) | (u32(d[p + 3]) << 24);
  p += 4;
  return true;
}
bool PopLe64(const u8 *d, std::size_t n, std::size_t &p, u64 &v) {
  if (p > n || 8 > n - p) return false;
  v = 0;
  for (int i = 0; i < 8; ++i)
    v |= u64(d[p + i]) << (8 * i);
  p += 8;
  return true;
}
constexpr u32 kMaxPendingDiscBytes = 24u * 1024u * 1024u;
} // namespace

void SaveDiscState(std::vector<u8> &out) {
  // Wait for any in-flight host disk-read thread to finish so no host thread is active.
  if (s_drive.data.valid()) {
    s_drive.pending_bytes = s_drive.data.get();
    s_drive.has_pending_bytes = true;
  }
  out.clear();
  out.push_back(s_drive.busy ? 1u : 0u);
  out.push_back(s_drive.done ? 1u : 0u);
  PushLe32(out, s_drive.address);
  PushLe64(out, s_drive.last_end);
  PushLe64(out, s_drive.last_end_ticks);
  out.push_back(s_drive.has_pending_bytes ? 1u : 0u);
  const u32 len = s_drive.has_pending_bytes ? static_cast<u32>(s_drive.pending_bytes.size()) : 0u;
  PushLe32(out, len);
  if (len > 0)
    out.insert(out.end(), s_drive.pending_bytes.begin(), s_drive.pending_bytes.end());
}

bool ValidateDiscState(const u8 *data, std::size_t size, std::string *error) {
  std::size_t p = 0;
  if (size < 2 || data[0] > 1u || data[1] > 1u) {
    if (error) *error = "corrupt disc state";
    return false;
  }
  p = 2;
  u32 addr = 0, len = 0;
  u64 le = 0, lt = 0;
  if (!PopLe32(data, size, p, addr) || !PopLe64(data, size, p, le) ||
      !PopLe64(data, size, p, lt) || p >= size || data[p] > 1u) {
    if (error) *error = "corrupt disc state";
    return false;
  }
  ++p;
  if (!PopLe32(data, size, p, len) || len > kMaxPendingDiscBytes || len != size - p) {
    if (error) *error = "corrupt disc state length";
    return false;
  }
  return true;
}

bool LoadDiscState(Host &, const u8 *data, std::size_t size, std::string *error) {
  if (!ValidateDiscState(data, size, error))
    return false;
  if (s_drive.data.valid())
    s_drive.data.get();
  s_drive.disc.Forget();
  std::size_t p = 0;
  s_drive.busy = data[p++] != 0;
  s_drive.done = data[p++] != 0;
  PopLe32(data, size, p, s_drive.address);
  PopLe64(data, size, p, s_drive.last_end);
  PopLe64(data, size, p, s_drive.last_end_ticks);
  s_drive.has_pending_bytes = data[p++] != 0;
  u32 len = 0;
  PopLe32(data, size, p, len);
  s_drive.pending_bytes.assign(data + p, data + p + len);
  return true;
}

} // namespace mp7::hle
