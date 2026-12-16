#include "core.hpp"
#include "devices.hpp"
#include "exit_codes.hpp"
#include "precise_sleep.hpp"
#include "sampler.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace gp7 {
namespace {

constexpr u32 kRamSize = 24 * 1024 * 1024;
constexpr u32 kLockedCacheBase = 0xE0000000u;
constexpr u32 kTimerRatio = 12;  // CPU cycles per time-base tick

// Special registers that the hooks see (the others live in CPUState).
enum : u16 {
  kDsisr = 18, kDar = 19, kDec = 22, kTbl = 268, kTbu = 269, kTblWrite = 284, kTbuWrite = 285,
  kPvr = 287, kUpmc1 = 937, kUpmc2 = 938, kUpmc3 = 941, kUpmc4 = 942, kPmc1 = 953,
  kPmc2 = 954, kPmc3 = 957, kPmc4 = 958, kWpar = 921, kDmau = 922, kDmal = 923,
  kHid0 = 1008, kHid1 = 1009, kHid2 = 920,
};

bool Earlier(const auto &a, const auto &b) {
  return a.when != b.when ? a.when > b.when : a.order > b.order;  // for a min-heap
}

u32 ExceptionMsr(u32 msr) {
  constexpr u32 clear = PPC_MSR_POW | PPC_MSR_EE | PPC_MSR_PR | PPC_MSR_FP | PPC_MSR_FE0 |
                        PPC_MSR_SE | PPC_MSR_BE | PPC_MSR_FE1 | PPC_MSR_IR | PPC_MSR_DR |
                        PPC_MSR_PM | PPC_MSR_RI | PPC_MSR_LE;
  u32 next = msr & ~clear;
  if (msr & PPC_MSR_ILE)
    next |= PPC_MSR_LE;
  return next;
}

void ProgramException(CPUState *cpu, u32 cause, u32 cia) {
  cpu->program_exception |= cause;
  cpu->srr0 = cia;
  cpu->srr1 = (cpu->msr & PPC_MSR_RFI_MASK) | cause;
  cpu->exception |= PPC_EXC_PROGRAM;
  cpu->msr = ExceptionMsr(cpu->msr);
  cpu->pc = ((cpu->msr & PPC_MSR_IP) ? 0xFFF00000u : 0u) + PPC_VECTOR_PROGRAM;
}

} // namespace

u64 LoadBig(const u8 *p, u32 size) {
  u64 value = 0;
  for (u32 i = 0; i < size; ++i)
    value = value << 8 | p[i];
  return value;
}

void StoreBig(u8 *p, u64 value, u32 size) {
  for (u32 i = size; i > 0; --i, value >>= 8)
    p[i - 1] = static_cast<u8>(value);
}

Core::Core() : m_ram(kRamSize) {
  m_cpu.ram = m_ram.data();
  m_cpu.ram_size = kRamSize;
  m_cpu.external_read = HookRead;
  m_cpu.external_write = HookWrite;
  m_cpu.external_read32 = HookRead32;
  m_cpu.external_write32 = HookWrite32;
  m_cpu.external_pointer = HookPointer;
  m_cpu.spr_read = HookSprRead;
  m_cpu.spr_write = HookSprWrite;
  m_cpu.cache_control = HookCache;
  m_cpu.instruction_fallback = HookFallback;
  m_cpu.external_user_data = this;
  // As the console's boot code leaves them (see the emulator's BS2 setup).
  m_spr[kPvr] = 0x00083214;
  m_spr[kHid0] = 0x0011C464;
  m_spr[kHid1] = 0x80000000;
  m_cpu.hid2 = 0xE0000000;
  m_cpu.msr = PPC_MSR_RI | PPC_MSR_DR | PPC_MSR_IR | PPC_MSR_FP;
  m_events.reserve(64);
}

Core::~Core() = default;

bool Core::LoadModule(const std::string &path, const std::string &overlays,
                      const std::string &patch_set) {
  if (!m_library.Open(path.c_str())) {
    std::fprintf(stderr, "[native] can't open the module %s\n", path.c_str());
    return false;
  }
  const auto get = reinterpret_cast<StaticRecompGetModuleFn>(
      m_library.GetSymbolAddress(STATICRECOMP_GET_MODULE_SYMBOL));
  const StaticRecompModuleDesc *desc = get ? get() : nullptr;
  const char *why = nullptr;
  if (!desc)
    why = "no module table";
  else if (desc->abi_version != STATICRECOMP_ABI_VERSION)
    why = "other module version";
  else if (desc->cpu_abi_version != GXRUNTIME_CPU_ABI_VERSION ||
           desc->cpu_state_size != sizeof(CPUState))
    why = "other CPU state layout";
  else if (!desc->dispatch || !desc->chunk_ranges || !desc->chunk_hashes)
    why = "no dispatch or chunk table";
  else if (desc->num_rel_modules != 0)
    why = "RELs inside the main module aren't supported here; use the overlay library";
  if (why) {
    std::fprintf(stderr, "[native] can't use the module %s: %s\n", path.c_str(), why);
    return false;
  }
  if (!patch_set.empty() && overlays.empty()) {
    std::fprintf(stderr, "[native] patch set \"%s\" needs --native-overlays\n", patch_set.c_str());
    return false;
  }
  m_module = desc;
  m_chunk_state.assign(desc->num_chunk_ranges, kUnverified);
  m_chunk_hashes.assign(desc->chunk_hashes, desc->chunk_hashes + desc->num_chunk_ranges);
  BuildChunkGranules();
  std::fprintf(stderr, "[native] module loaded: %s entry=0x%08X\n", path.c_str(),
               desc->entry_point);
  if (!overlays.empty()) {
    StaticRecompOverlays::Configure(overlays);
    if (!patch_set.empty()) {
      if (!StaticRecompOverlays::EnablePatchSet(patch_set)) {
        std::fprintf(stderr, "[native] the overlay library %s has no patch set \"%s\"\n",
                     overlays.c_str(), patch_set.c_str());
        return false;
      }
      std::fprintf(stderr, "[native] patch set on: %s\n", patch_set.c_str());
    }
    if (!m_overlays.Load(desc->game_id) && !patch_set.empty()) {
      std::fprintf(stderr, "[native] patch set \"%s\" needs the overlay library, which didn't load\n",
                   patch_set.c_str());
      return false;
    }
    m_overlays.SetWriteCallback([this](u32 address, u32 length) {
      InvalidateCode(address, length);
    });
  }
  return true;
}

int Core::TimedHle(CPUState *cpu, u32 address) {
  Core &core = Of(cpu);
  if (!core.m_profile.on)
    return core.m_hle_hook(cpu, address);
  if (address == 0x800A8BBCu) {  // DVDLowRead(address, length, offset, callback)
    ++core.m_profile.disc_reads;
    core.m_profile.disc_bytes += cpu->gpr[4];
  }
  const auto t0 = std::chrono::steady_clock::now();
  const int handled = core.m_hle_hook(cpu, address);
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  core.AddProfileTime(&Profile::hle, &FieldProfile::hle, seconds);
  if (seconds > core.m_field_profile.worst_hle) {
    core.m_field_profile.worst_hle = seconds;
    core.m_field_profile.worst_hle_address = address;
  }
  return handled;
}

void Core::AttachHleHook(int (*hook)(CPUState *cpu, u32 address)) {
  using SetHook = void (*)(int (*)(CPUState *, u32));
  // GP7_PROFILE times every replaced call (TimedHle forwards).
  m_hle_hook = hook;
  if (hook && std::getenv("GP7_PROFILE"))
    hook = TimedHle;
  const auto attach = [hook](void *symbol, const char *what) {
    if (symbol)
      reinterpret_cast<SetHook>(symbol)(hook);
    else
      std::fprintf(stderr, "[hle] %s can't call host functions; build it again\n", what);
  };
  attach(m_library.GetSymbolAddress("ppc_set_hle_hook"), "the recompiled module");
  if (m_overlays.IsLoaded())
    attach(m_overlays.GetSymbol("ppc_set_hle_hook"), "the overlay library");
}

void Core::SetTimeBase(u64 ticks) {
  m_tb_start = ticks - m_cycles / kTimerRatio;
  m_cpu.timebase = ticks;
}

void Core::ExecutableReloaded() {
  std::fill(m_chunk_state.begin(), m_chunk_state.end(), kUnverified);
  m_chunk_hashes.assign(m_module->chunk_hashes, m_module->chunk_hashes + m_module->num_chunk_ranges);
  m_overlays.Reset();
  m_overlays.PatchMain(Ram(), RamSize());
}

void Core::InvalidateCode(u32 address, u32 length) {
  if (!m_module || length == 0)
    return;
  const StaticRecompRange *chunks = m_module->chunk_ranges;
  const StaticRecompRange *end = chunks + m_module->num_chunk_ranges;
  const StaticRecompRange *chunk = std::upper_bound(
      chunks, end, address, [](u32 value, const StaticRecompRange &r) { return value < r.end; });
  for (; chunk != end && chunk->start < address + length; ++chunk)
    m_chunk_state[chunk - chunks] = kUnverified;
}

// ---- clock and events -------------------------------------------------------

u64 Core::Cycles() { return m_cycles; }

// The generated code leaves its back-edge check to the downcount (it returns
// at -256), so this mustn't reset it in the middle of a dispatch.
void Core::Flush() {
  const s64 spent = -m_cpu.downcount;
  if (spent > m_credited) {
    m_cycles += static_cast<u64>(spent - m_credited);
    m_credited = spent;
  }
  m_cpu.timebase = m_tb_start + m_cycles / kTimerRatio;
}

void Core::EndDispatch() {
  if (m_cpu.downcount >= 0 && m_credited == 0)
    m_cpu.downcount = -1;  // every dispatch costs at least one cycle
  Flush();
  m_cpu.downcount = 0;
  m_credited = 0;
}

void Core::Schedule(s64 cycles, Callback callback, void *context, u64 userdata) {
  m_events.push_back({m_cycles + static_cast<u64>(std::max<s64>(cycles, 0)), m_order++, callback,
                      context, userdata});
  std::push_heap(m_events.begin(), m_events.end(), [](auto &a, auto &b) { return Earlier(a, b); });
}

void Core::Post(s64 cycles, Callback callback, void *context, u64 userdata) {
  const std::lock_guard lock(m_posted_mutex);
  m_posted.push_back({static_cast<u64>(std::max<s64>(cycles, 0)), 0, callback, context, userdata});
  m_has_posted.store(true, std::memory_order_release);
}

void Core::Cancel(Callback callback, void *context) {
  const auto before = m_events.size();
  std::erase_if(m_events, [&](const Event &e) {
    return e.callback == callback && e.context == context;
  });
  if (m_events.size() != before)
    std::make_heap(m_events.begin(), m_events.end(), [](auto &a, auto &b) { return Earlier(a, b); });
}

void Core::RunDueEvents() {
  if (m_has_posted.load(std::memory_order_acquire)) {
    std::vector<Event> posted;
    {
      const std::lock_guard lock(m_posted_mutex);
      posted.swap(m_posted);
      m_has_posted.store(false, std::memory_order_relaxed);
    }
    for (const Event &e : posted)
      Schedule(static_cast<s64>(e.when), e.callback, e.context, e.userdata);
  }
  while (!m_events.empty() && m_events.front().when <= m_cycles) {
    std::pop_heap(m_events.begin(), m_events.end(), [](auto &a, auto &b) { return Earlier(a, b); });
    const Event e = m_events.back();
    m_events.pop_back();
    if (!m_profile.on) {
      e.callback(e.context, e.userdata, static_cast<s64>(m_cycles - e.when));
      continue;
    }
    const auto t0 = std::chrono::steady_clock::now();
    e.callback(e.context, e.userdata, static_cast<s64>(m_cycles - e.when));
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    AddProfileTime(&Profile::events, &FieldProfile::events, seconds);
    if (seconds > m_field_profile.worst_event) {
      m_field_profile.worst_event = seconds;
      m_field_profile.worst_event_callback = reinterpret_cast<const void *>(e.callback);
    }
  }
}

// ---- interrupts -------------------------------------------------------------

void Core::SetInterrupt(u32 cause, bool asserted) {
  if (asserted)
    m_cause |= cause;
  else
    m_cause &= ~cause;
}

void Core::UpdateInterrupts() {}

void Core::TakeException(u32 vector) {
  m_cpu.srr0 = m_cpu.pc;
  m_cpu.srr1 = m_cpu.msr & PPC_MSR_RFI_MASK;
  m_cpu.msr = ExceptionMsr(m_cpu.msr);
  m_cpu.pc = ((m_cpu.msr & PPC_MSR_IP) ? 0xFFF00000u : 0u) + vector;
  ++m_interrupts;
}

u32 Core::ReadDecrementer() {
  return m_dec_value - static_cast<u32>((m_cycles - m_dec_cycles) / kTimerRatio);
}

void Core::WriteDecrementer(u32 value) {
  const u32 old = ReadDecrementer();
  Cancel(OnDecrementer, this);
  m_dec_value = value;
  m_dec_cycles = m_cycles;
  if (!(old >> 31) && (value >> 31))
    m_dec_pending = true;
  else
    Schedule(static_cast<s64>((u64{value} + 1) * kTimerRatio), OnDecrementer, this, 0);
}

void Core::OnDecrementer(void *context, u64, s64) { static_cast<Core *>(context)->m_dec_pending = true; }

// ---- memory -----------------------------------------------------------------

void Core::Map(u32 base, u32 size, RegisterWindow *window) {
  m_windows.insert(m_windows.begin(), {base, size, window});
}

u32 Core::Physical(u32 ea) const {
  const u32 top = ea >> 28;
  if (top == 0x8 || top == 0xC)
    return ea & 0x3FFFFFFFu;
  if (!(m_cpu.msr & PPC_MSR_DR) || ea < 0x80000000u)
    return ea & 0x3FFFFFFFu;  // real mode, or code that uses physical addresses
  return ~0u;
}

u8 *Core::RamAt(u32 physical, u32 size) {
  return physical < kRamSize && size <= kRamSize - physical ? m_ram.data() + physical : nullptr;
}

RegisterWindow *Core::WindowAt(u32 physical) {
  for (const Window &w : m_windows) {
    if (physical - w.base < w.size)
      return w.window;
  }
  return nullptr;
}

u64 Core::ReadPhysical(u32 ea, u32 size) {
  if (ea - kLockedCacheBase < m_locked_cache.size())
    return LoadBig(m_locked_cache.data() + (ea - kLockedCacheBase), size);
  const u32 physical = Physical(ea);
  if (u8 *p = RamAt(physical, size))
    return LoadBig(p, size);
  if (RegisterWindow *window = WindowAt(physical)) {
    Flush();
    if (!m_profile.on)
      return window->Read(physical, size);
    const auto t0 = std::chrono::steady_clock::now();
    const u64 value = window->Read(physical, size);
    AddProfileTime(&Profile::mmio, &FieldProfile::mmio,
                   std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    return value;
  }
  std::fprintf(stderr, "[native] read of %u bytes at 0x%08X (pc 0x%08X lr 0x%08X): nothing there\n",
               size, ea, m_cpu.pc, m_cpu.lr);
  return 0;
}

void Core::WritePhysical(u32 ea, u64 value, u32 size) {
  if (ea - kLockedCacheBase < m_locked_cache.size()) {
    StoreBig(m_locked_cache.data() + (ea - kLockedCacheBase), value, size);
    return;
  }
  if ((ea & 0xFFFFF000u) == 0xCC008000u && m_video) {
    m_video->PipeWrite(value, size);
    return;
  }
  const u32 physical = Physical(ea);
  if (u8 *p = RamAt(physical, size)) {
    StoreBig(p, value, size);
    return;
  }
  if (RegisterWindow *window = WindowAt(physical)) {
    Flush();
    if (!m_profile.on) {
      window->Write(physical, value, size);
      return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const double in_field = m_on_field_seconds;
    window->Write(physical, value, size);
    AddProfileTime(&Profile::mmio, &FieldProfile::mmio,
                   std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() -
                       (m_on_field_seconds - in_field));
    return;
  }
  std::fprintf(stderr,
               "[native] write of %u bytes at 0x%08X (pc 0x%08X lr 0x%08X): nothing there\n", size,
               ea, m_cpu.pc, m_cpu.lr);
}

u64 Core::HookRead(CPUState *cpu, u32 ea, u8 size) { return Of(cpu).ReadPhysical(ea, size); }
void Core::HookWrite(CPUState *cpu, u32 ea, u64 value, u8 size) {
  Of(cpu).WritePhysical(ea, value, size);
}
u32 Core::HookRead32(CPUState *cpu, u32 ea, u8) {
  return static_cast<u32>(Of(cpu).ReadPhysical(ea, 4));
}
void Core::HookWrite32(CPUState *cpu, u32 ea, u32 value, u8) { Of(cpu).WritePhysical(ea, value, 4); }

void *Core::HookPointer(CPUState *cpu, u32 ea, u32 size) {
  Core &core = Of(cpu);
  if (ea - kLockedCacheBase < core.m_locked_cache.size() && size != 0 &&
      size <= core.m_locked_cache.size() - (ea - kLockedCacheBase))
    return core.m_locked_cache.data() + (ea - kLockedCacheBase);
  return nullptr;
}

// ---- special registers and odd instructions --------------------------------

u32 Core::HookSprRead(CPUState *cpu, u16 spr, u32 cia) {
  Core &core = Of(cpu);
  if (spr >= 1024) {
    ProgramException(cpu, PPC_PROGRAM_ILLEGAL, cia);
    return 0;
  }
  core.Flush();
  switch (spr) {
  case kDsisr: return cpu->dsisr;
  case kDar: return cpu->dar;
  case kDec: return core.ReadDecrementer();
  case kTbl: return static_cast<u32>(cpu->timebase);
  case kTbu: return static_cast<u32>(cpu->timebase >> 32);
  case kWpar: return (core.m_spr[kWpar] & ~1u) | (core.m_video && core.m_video->PipeHasData());
  case kUpmc1: return core.m_spr[kPmc1];
  case kUpmc2: return core.m_spr[kPmc2];
  case kUpmc3: return core.m_spr[kPmc3];
  case kUpmc4: return core.m_spr[kPmc4];
  case kHid2: return cpu->hid2;
  default: return core.m_spr[spr];
  }
}

void Core::HookSprWrite(CPUState *cpu, u16 spr, u32 value, u32 cia) {
  Core &core = Of(cpu);
  if (spr >= 1024) {
    ProgramException(cpu, PPC_PROGRAM_ILLEGAL, cia);
    return;
  }
  core.Flush();
  switch (spr) {
  case kDsisr: cpu->dsisr = value; return;
  case kDar: cpu->dar = value; return;
  case kDec: core.WriteDecrementer(value); return;
  case kTblWrite:
    core.SetTimeBase((cpu->timebase & 0xFFFFFFFF00000000ull) | value);
    return;
  case kTbuWrite:
    core.SetTimeBase((cpu->timebase & 0xFFFFFFFFull) | u64{value} << 32);
    return;
  case kPvr: return;
  case kHid1: core.m_spr[kHid1] = value & 0xF8000000u; return;
  case kHid2: cpu->hid2 = value; return;
  case kWpar:
    core.m_spr[kWpar] = value;
    if (core.m_video)
      core.m_video->PipeReset();
    return;
  case kDmal: {
    core.m_spr[kDmal] = value;
    if (value & 2) {  // DMA_T: move lines between memory and the locked cache
      const u32 dmau = core.m_spr[kDmau];
      u32 lines = (dmau & 0x1F) << 2 | (value >> 2 & 3);
      if (lines == 0)
        lines = 128;
      const u32 memory = dmau & ~31u, cache = (value & ~31u) - kLockedCacheBase;
      const u32 bytes = lines * 32;
      u8 *ram = core.RamAt(core.Physical(memory), bytes);
      if (ram && cache <= core.m_locked_cache.size() - bytes) {
        if (value & 0x10)
          std::memcpy(core.m_locked_cache.data() + cache, ram, bytes);
        else
          std::memcpy(ram, core.m_locked_cache.data() + cache, bytes);
      }
      core.m_spr[kDmal] &= ~2u;
    }
    return;
  }
  default: core.m_spr[spr] = value; return;
  }
}

void Core::HookCache(CPUState *cpu, u8 operation, u32 ea, u32) {
  if (operation == PPC_CACHE_ICBI) {
    Core &core = Of(cpu);
    const bool timed = core.m_profile.on;
    const auto t0 = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    core.m_overlays.OnICacheInvalidate(ea & ~31u, 32);
    core.InvalidateCode(ea & ~31u, 32);
    if (timed)
      core.AddProfileTime(&Profile::icache, &FieldProfile::icache,
                          std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
  }
}

void Core::HookFallback(CPUState *cpu, u32 raw, u32 cia) {
  Core &core = Of(cpu);
  ++core.m_fallbacks;
  cpu->pc = cia + 4;
  const u32 op = raw >> 26, xo = (raw >> 1) & 0x3FF;
  const u32 rd = (raw >> 21) & 31, ra = (raw >> 16) & 31, rb = (raw >> 11) & 31;
  if (op == 31) {
    const u16 spr = static_cast<u16>(((raw >> 16) & 31) | ((raw >> 6) & 0x3E0));
    switch (xo) {
    case 339: cpu->gpr[rd] = HookSprRead(cpu, spr, cia); cpu->downcount -= 1; return;
    case 467: HookSprWrite(cpu, spr, cpu->gpr[rd], cia); cpu->downcount -= 2; return;
    case 982:  // icbi
      HookCache(cpu, PPC_CACHE_ICBI, (ra ? cpu->gpr[ra] : 0) + cpu->gpr[rb], cia);
      cpu->downcount -= 4;
      return;
    case 86: case 54: case 470:  // dcbf, dcbst, dcbi: no data cache here
    case 598: case 854: case 306: case 566:  // sync, eieio, tlbie, tlbsync
      cpu->downcount -= 5;
      return;
    default: break;
    }
  } else if (op == 19 && xo == 150) {  // isync
    return;
  }
  if (core.m_unknown_instructions[cia]++ == 0)
    std::fprintf(stderr, "[native] instruction 0x%08X at 0x%08X isn't handled; skipped\n", raw, cia);
}

// ---- dispatcher -------------------------------------------------------------

void Core::BuildChunkGranules() {
  m_chunk_granules.clear();
  const u32 count = m_module->num_chunk_ranges;
  if (count == 0 || count > 0x7FFF)
    return;
  const StaticRecompRange *chunks = m_module->chunk_ranges;
  u32 low = ~0u, high = 0;
  for (u32 i = 0; i < count; ++i) {
    low = std::min(low, chunks[i].start);
    high = std::max(high, chunks[i].end);
  }
  if (high <= low || high - low > 64u << 20)
    return;  // not the layout this expects; ChunkIndex searches
  m_granule_base = low & ~((1u << kGranuleShift) - 1);
  const u32 granules = ((high - m_granule_base) >> kGranuleShift) + 1;
  m_chunk_granules.assign(granules, kNoChunk);
  // Every granule takes the chunk of its first and last byte; when those differ
  // (or only part of it is code) it is searched.
  for (u32 g = 0; g < granules; ++g) {
    const u32 first = m_granule_base + (g << kGranuleShift);
    const u32 last = first + (1u << kGranuleShift) - 4;
    const int a = SearchChunk(first), b = SearchChunk(last);
    m_chunk_granules[g] = a == b ? static_cast<s16>(a) : kMixedGranule;
  }
  // A chunk edge in the middle of a granule (also a chunk smaller than one).
  constexpr u32 mask = (1u << kGranuleShift) - 1;
  for (u32 i = 0; i < count; ++i) {
    if (chunks[i].start & mask)
      m_chunk_granules[(chunks[i].start - m_granule_base) >> kGranuleShift] = kMixedGranule;
    if (chunks[i].end & mask)
      m_chunk_granules[(chunks[i].end - m_granule_base) >> kGranuleShift] = kMixedGranule;
  }
}

int Core::ChunkIndex(u32 address) const {
  const u32 granule = (address - m_granule_base) >> kGranuleShift;
  if (granule < m_chunk_granules.size()) {
    const s16 index = m_chunk_granules[granule];
    if (index != kMixedGranule)
      return index;
  } else if (!m_chunk_granules.empty()) {
    return -1;  // outside every chunk
  }
  return SearchChunk(address);
}

int Core::SearchChunk(u32 address) const {
  const StaticRecompRange *chunks = m_module->chunk_ranges;
  const StaticRecompRange *end = chunks + m_module->num_chunk_ranges;
  const StaticRecompRange *chunk = std::upper_bound(
      chunks, end, address, [](u32 value, const StaticRecompRange &r) { return value < r.end; });
  return chunk != end && address >= chunk->start ? static_cast<int>(chunk - chunks) : -1;
}

void Core::VerifyChunk(u32 index) {
  const StaticRecompRange &chunk = m_module->chunk_ranges[index];
  const u8 *bytes = RamAt(Physical(chunk.start), chunk.end - chunk.start);
  if (!bytes) {
    m_chunk_state[index] = kFailed;
    return;
  }
  u64 hash = 0xCBF29CE484222325ull;  // FNV-1a 64, as the generator writes it
  for (u32 i = 0; i < chunk.end - chunk.start; ++i)
    hash = (hash ^ bytes[i]) * 0x100000001B3ull;
  if (m_chunk_hashes[index] == 0)
    m_chunk_hashes[index] = hash;
  m_chunk_state[index] = hash == m_chunk_hashes[index] ? kVerified : kFailed;
  if (m_chunk_state[index] == kFailed && !m_overlays.HasPatchedCode(chunk.start))
    std::fprintf(stderr, "[native] code at 0x%08X-0x%08X differs from the module\n", chunk.start,
                 chunk.end);
}

bool Core::Dispatch(u32 pc) {
  const int index = pc >= 0x80000000u ? ChunkIndex(pc) : -1;
  if (index >= 0) {
    if (m_chunk_state[index] == kUnverified) {
      const auto t0 = m_profile.on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      VerifyChunk(static_cast<u32>(index));
      if (m_profile.on)
        AddProfileTime(&Profile::verify, &FieldProfile::verify,
                       std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    if (m_chunk_state[index] == kVerified)
      return m_module->dispatch(&m_cpu, pc) != 0;
  }
  if (!m_overlays.IsLoaded())
    return false;
  StaticRecompOverlays::Lookup lookup;
  if (m_profile.on) {
    const auto t0 = std::chrono::steady_clock::now();
    lookup = m_overlays.Find(pc, m_cpu.msr, Ram(), RamSize());
    AddProfileTime(&Profile::overlay_find, &FieldProfile::overlay_find,
                   std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
  } else {
    lookup = m_overlays.Find(pc, m_cpu.msr, Ram(), RamSize());
  }
  if (lookup == StaticRecompOverlays::Lookup::Dispatchable && m_overlays.Dispatch(&m_cpu, pc)) {
    ++m_overlay_dispatches;
    return true;
  }
  return false;
}

void Core::OnField() {
  const auto entered = m_profile.on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  struct Leave {
    Core &core;
    std::chrono::steady_clock::time_point entered;
    ~Leave() {
      if (core.m_profile.on && entered.time_since_epoch().count() != 0)
        core.m_on_field_seconds +=
            std::chrono::duration<double>(std::chrono::steady_clock::now() - entered).count();
    }
  } leave{*this, entered};
  ++m_fields;
  m_last_field_cycles = m_cycles;
  if (m_field_hook)
    m_field_hook(m_field_hook_context, m_fields);
  if (m_reported_stuck) {
    std::fprintf(stderr, "[watchdog] going again after %.2f s\n",
                 static_cast<double>(m_cycles) / kCyclesPerSecond);
    m_reported_stuck = false;
  }
  m_pc_samples.clear();
  m_note = nullptr;
  ProfileField();
  if (m_options.pace && !m_options.deterministic) {
    // Guest time against the host clock from a base point. After a stall of the
    // host (more than 100 ms behind), the base moves to now instead of running
    // fast to catch up.
    const auto now = std::chrono::steady_clock::now();
    if (!m_pace_started) {
      std::lock_guard lock(m_pace_mutex);
      m_pace_started = true;
      m_pace_time = now;
      m_pace_cycles = m_cycles;
    }
    const auto due = m_pace_time + std::chrono::nanoseconds(
                                       (m_cycles - m_pace_cycles) * 1000 / (kCyclesPerSecond / 1'000'000));
    if (now > due + std::chrono::milliseconds(100)) {
      std::lock_guard lock(m_pace_mutex);
      m_pace_time = now;
      m_pace_cycles = m_cycles;
    } else {
      if (m_profile.on && due > now)
        AddProfileTime(&Profile::pace_sleep, &FieldProfile::pace_sleep,
                       std::chrono::duration<double>(due - now).count());
      PreciseSleepUntil(due);
    }
  }
}

std::chrono::steady_clock::time_point Core::HostTimeForCycles(u64 cycles) const {
  std::lock_guard lock(m_pace_mutex);
  if (!m_pace_started)
    return std::chrono::steady_clock::now();
  const s64 delta = static_cast<s64>(cycles - m_pace_cycles);
  return m_pace_time + std::chrono::nanoseconds(delta * 1000 / (kCyclesPerSecond / 1'000'000));
}

void Core::ProfileField() {
  static const bool on = std::getenv("GP7_PROFILE") != nullptr;
  static const double slow_limit = [] {
    const char *ms = std::getenv("GP7_PROFILE_SLOW_MS");
    return (ms && *ms ? std::atof(ms) : 30.0) / 1000.0;
  }();
  Profile &p = m_profile;
  p.on = on;
  if (!on)
    return;
  const auto now = std::chrono::steady_clock::now();
  if (p.fields == 0) {
    p.start = p.last_field = now;
    p.fields = 1;
    m_field_profile = FieldProfile{};
    m_field_profile.cycles = m_cycles;
    return;
  }
  const double field = std::chrono::duration<double>(now - p.last_field).count();
  p.last_field = now;
  ++p.fields;
  // Pacing sleeps after this point, so a field's time here is its work plus the
  // previous field's sleep; count work only.
  if (field > 0.020)
    ++p.slow_fields;
  p.worst_field = std::max(p.worst_field, field);
  {
    // One line for a slow field: where its real time went. "guest code" is the rest.
    FieldProfile &f = m_field_profile;
    if (field - f.pace_sleep > slow_limit) {
      const double ms = 1000.0;
      const double rest = field - f.pace_sleep - f.idle_wait - f.xfb_wait - f.hle - f.events -
                          f.icache - f.overlay_find - f.verify - f.mmio;
      std::fprintf(stderr,
                   "[profile] slow field %llu at %.2f guest s: %.1f ms (%.1f guest ms, %llu VI "
                   "fields): pacing sleep %.1f, wait GPU at idle %.1f, wait GPU at frame %.1f, "
                   "replaced calls %.1f (worst %.1f at 0x%08X), events %.1f (worst %.1f, %p), "
                   "icbi %.1f, overlay lookup %.1f, code check %.1f, registers %.1f, guest code and the "
                   "rest %.1f\n",
                   static_cast<unsigned long long>(m_fields),
                   static_cast<double>(m_cycles) / kCyclesPerSecond, field * ms,
                   static_cast<double>(m_cycles - f.cycles) * ms / kCyclesPerSecond,
                   static_cast<unsigned long long>(f.vi_fields), f.pace_sleep * ms,
                   f.idle_wait * ms, f.xfb_wait * ms, f.hle * ms, f.worst_hle * ms,
                   f.worst_hle_address, f.events * ms, f.worst_event * ms,
                   f.worst_event_callback, f.icache * ms, f.overlay_find * ms, f.verify * ms,
                   f.mmio * ms, rest * ms);
    }
    f = FieldProfile{};
    f.cycles = m_cycles;
  }
  const double total = std::chrono::duration<double>(now - p.start).count();
  if (total >= 5.0) {
    const double run = total - p.idle_wait - p.xfb_wait - p.pace_sleep - p.hle - p.events -
                       p.icache - p.overlay_find - p.verify - p.mmio;
    const VideoCounts video = m_video_counter ? m_video_counter() : VideoCounts{};
    std::fprintf(stderr,
                 "[profile] %.1f s at %.2f guest s: %.1f fields/s; guest code %.0f%%, wait GPU at idle "
                 "%.0f%%, wait GPU at frame %.0f%%, pacing sleep %.0f%%, replaced calls %.1f%%, "
                 "events %.1f%%, icbi %.1f%%, overlay lookup %.1f%%, code check %.1f%%, registers %.1f%%; "
                 "fields over 20 ms %llu, "
                 "worst %.1f ms; VI fields %llu, swaps %llu, new frames presented %llu, shaders made %llu; "
                 "disc reads %llu, %.2f MB\n",
                 total, static_cast<double>(m_cycles) / kCyclesPerSecond, (p.fields - 1) / total,
                 100 * run / total, 100 * p.idle_wait / total, 100 * p.xfb_wait / total,
                 100 * p.pace_sleep / total, 100 * p.hle / total, 100 * p.events / total,
                 100 * p.icache / total, 100 * p.overlay_find / total, 100 * p.verify / total,
                 100 * p.mmio / total,
                 static_cast<unsigned long long>(p.slow_fields), p.worst_field * 1000,
                 static_cast<unsigned long long>(p.vi_fields),
                 static_cast<unsigned long long>(video.swaps - m_last_video_counts.swaps),
                 static_cast<unsigned long long>(video.presented - m_last_video_counts.presented),
                 static_cast<unsigned long long>(video.shaders - m_last_video_counts.shaders),
                 static_cast<unsigned long long>(p.disc_reads), p.disc_bytes / 1048576.0);
    m_last_video_counts = video;
    {
      std::vector<std::pair<u32, u32>> top(m_window_pc_samples.begin(), m_window_pc_samples.end());
      std::sort(top.begin(), top.end(), [](auto &a, auto &b) { return a.second > b.second; });
      u64 samples = 0;
      for (const auto &[pc, count] : top)
        samples += count;
      std::fprintf(stderr, "[profile]   %.2f M dispatches/s, %.0f guest cycles each; most sampled guest pcs:",
                   (m_dispatches - m_window_dispatches) / total / 1e6,
                   static_cast<double>(m_cycles - m_window_cycles) /
                       static_cast<double>(std::max<u64>(m_dispatches - m_window_dispatches, 1)));
      m_window_dispatches = m_dispatches;
      m_window_cycles = m_cycles;
      for (std::size_t i = 0; i < top.size() && i < 4; ++i)
        std::fprintf(stderr, " 0x%08X %.0f%%", top[i].first, 100.0 * top[i].second / std::max<u64>(samples, 1));
      std::fprintf(stderr, "\n");
      m_window_pc_samples.clear();
    }
    p = Profile{};
    p.on = true;
    p.start = p.last_field = now;
    p.fields = 1;
  }
}

void Core::ReportStuck(const char *why) {
  std::vector<std::pair<u32, u32>> top(m_pc_samples.begin(), m_pc_samples.end());
  std::sort(top.begin(), top.end(), [](auto &a, auto &b) { return a.second > b.second; });
  std::fprintf(stderr,
               "[watchdog] %s at %.2f s: pc 0x%08X lr 0x%08X msr 0x%08X; PI cause 0x%05X mask "
               "0x%05X%s%s\n",
               why, static_cast<double>(m_cycles) / kCyclesPerSecond, m_cpu.pc, m_cpu.lr, m_cpu.msr,
               m_cause, m_mask, m_note ? "; " : "", m_note ? m_note : "");
  for (std::size_t i = 0; i < top.size() && i < 8; ++i)
    std::fprintf(stderr, "[watchdog]   0x%08X  %u samples\n", top[i].first, top[i].second);
}

void Core::Watchdog() {
  if (m_options.watchdog_seconds <= 0 || m_reported_stuck)
    return;
  if (m_cycles - m_last_field_cycles >
      static_cast<u64>(m_options.watchdog_seconds * kCyclesPerSecond)) {
    ReportStuck(m_fields ? "no VI interrupt handled" : "no VI interrupt handled yet");
    m_reported_stuck = true;
  }
}

int Core::Run(const RunOptions &options) {
  m_options = options;
  m_pacing.store(options.pace && !options.deterministic, std::memory_order_relaxed);
  const u64 limit = options.seconds > 0
                        ? static_cast<u64>(options.seconds * kCyclesPerSecond)
                        : ~u64{0};
  m_overlays.PatchMain(Ram(), RamSize());
  std::unique_ptr<Sampler> sampler;
  if (const char *path = std::getenv("GP7_SAMPLE"); path && *path)
    sampler = Sampler::StartForThisThread(path, &m_cpu.pc);
  if (m_module->on_state_loaded)
    m_module->on_state_loaded(&m_cpu);
  int result = 0;
  while (!m_stop && m_cycles < limit) {
    if (m_cpu.msr & PPC_MSR_EE) {
      if (m_cause & m_mask & 0xFFFF)
        TakeException(0x500);
      else if (m_dec_pending) {
        m_dec_pending = false;
        TakeException(0x900);
      }
    }
    const u32 pc = m_cpu.pc;
    if ((m_dispatches & 255) == 0) {
      ++m_pc_samples[pc];
      if (m_profile.on)
        ++m_window_pc_samples[pc];
    }
    if (!Dispatch(pc)) {
      // main() puts this line in Logs/native-miss-<time>.txt (HostLog::WriteMissReport).
      const int chunk = pc >= 0x80000000u ? ChunkIndex(pc) : -1;
      const char *where = "outside the main DOL and every recompiled REL";
      if (chunk >= 0)
        where = m_chunk_state[chunk] == kVerified ? "the main DOL (no function there)"
                                                  : "the main DOL (its code differs from the recompiled one)";
      else if (m_overlays.IsLoaded()) {
        const auto lookup = m_overlays.Find(pc, m_cpu.msr, Ram(), RamSize());
        if (lookup == StaticRecompOverlays::Lookup::Mismatch)
          where = "a REL (its code differs from the recompiled one)";
        else if (lookup == StaticRecompOverlays::Lookup::Dispatchable)
          where = "a recompiled REL (no function there)";
      }
      char line[256];
      std::snprintf(line, sizeof(line), "[native] no native code at 0x%08X (lr 0x%08X msr 0x%08X), in %s; exit code %d",
                    pc, m_cpu.lr, m_cpu.msr, where, kExitNativeMiss);
      m_miss_line = line;
      std::fprintf(stderr, "%s\n", line);
      result = kExitNativeMiss;
      break;
    }
    ++m_dispatches;
    m_cpu.exception = 0;
    m_cpu.program_exception = 0;
    EndDispatch();
    if (m_cpu.pc == m_options.idle_pc && !m_events.empty() && m_events.front().when > m_cycles &&
        !m_has_posted.load(std::memory_order_acquire)) {
      if (m_idle_hook) {
        const auto t0 = std::chrono::steady_clock::now();
        m_idle_hook(m_idle_hook_context);
        if (m_profile.on)
          AddProfileTime(&Profile::idle_wait, &FieldProfile::idle_wait,
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
      }
      // The GPU thread may have posted an interrupt event (PE finish/token, CP) while
      // flushing; if so, deliver it at the current cycle instead of skipping ahead.
      if (!m_has_posted.load(std::memory_order_acquire)) {
        m_cycles = std::min(m_events.front().when, limit);
        m_cpu.timebase = m_tb_start + m_cycles / kTimerRatio;
        ++m_idle_skips;
      }
    }
    if ((!m_events.empty() && m_events.front().when <= m_cycles) ||
        m_has_posted.load(std::memory_order_acquire))
      RunDueEvents();
    if ((m_dispatches & 0xFFFF) == 0)
      Watchdog();
  }
  if (m_cycles >= limit)
    std::fprintf(stderr, "[native] stopped at the time limit, %.2f s\n",
                 static_cast<double>(m_cycles) / kCyclesPerSecond);
  return result;
}

void Core::PrintStats() {
  std::fprintf(stderr,
               "[native] %.2f guest s, %llu fields, %llu dispatches (%llu in overlays), %llu "
               "interrupts, %llu idle skips, %llu odd instructions; pc 0x%08X\n",
               static_cast<double>(m_cycles) / kCyclesPerSecond,
               static_cast<unsigned long long>(m_fields),
               static_cast<unsigned long long>(m_dispatches),
               static_cast<unsigned long long>(m_overlay_dispatches),
               static_cast<unsigned long long>(m_interrupts),
               static_cast<unsigned long long>(m_idle_skips),
               static_cast<unsigned long long>(m_fallbacks), m_cpu.pc);
  ReportStuck("where the guest was in the last field");
  m_overlays.PrintStats();
}

} // namespace gp7
