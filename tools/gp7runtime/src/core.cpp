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
  RegisterEventId(event_id::kCoreDecrementer, OnDecrementer, this);
  InitRegionCache();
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
  else if (!m_library.GetSymbolAddress("ppc_set_hle_hook"))
    why = "can't call host functions (out of date); run setup again";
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
    m_overlays.SetPackLoadedCallback([this](const Common::DynamicLibrary &lib, const char *name) {
      AttachHooksToLibrary(lib, name);
    });
  }
  return true;
}

bool Core::HasPatchSet(const std::string &patch_set) const {
  return m_overlays.HasPatchSet(patch_set);
}

bool Core::SetPatchSet(const std::string &patch_set) {
  StopLocalJumps();
  if (!m_overlays.SetPatchSet(patch_set))
    return false;
  if (m_module) {
    std::fill(m_chunk_state.begin(), m_chunk_state.end(), kUnverified);
    m_chunk_hashes.assign(m_module->chunk_hashes,
                          m_module->chunk_hashes + m_module->num_chunk_ranges);
  }
  return true;
}

int Core::TimedHle(CPUState *cpu, u32 address) {
  Core &core = Of(cpu);
  core.StopLocalJumpsHere();
  // The replaced functions may read cpu->timebase (mp7_hle_card Now): EndDispatch leaves it stale.
  core.PublishTimebase();
  if (!core.m_profile.on)
    return core.m_hle_hook(cpu, address);
  if (address == core.m_dvd_low_read_pc) {  // DVDLowRead(address, length, offset, callback)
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

void Core::AttachHooksToLibrary(const Common::DynamicLibrary &library, const char *what) {
  if (m_hle_hook) {
    using SetHook = void (*)(int (*)(CPUState *, u32));
    if (void *symbol = library.GetSymbolAddress("ppc_set_hle_hook"))
      reinterpret_cast<SetHook>(symbol)(TimedHle);
    else
      std::fprintf(stderr, "[hle] %s can't call host functions; build it again\n", what);
  }
  if (m_video) {
    using SetPipe = void (*)(u8 *, u64 *, void (*)());
    const char *slow = std::getenv("GP7_SLOW_GATHER_PIPE");
    VideoPort::GatherPipeFast pipe;
    if (!(slow && *slow && *slow != '0'))
      pipe = m_video->GatherPipe();
    static_assert(sizeof(size_t) == sizeof(u64), "the module counts pipe bytes in a u64");
    if (void *symbol = library.GetSymbolAddress("ppc_set_gather_pipe"))
      reinterpret_cast<SetPipe>(symbol)(pipe.base, reinterpret_cast<u64 *>(pipe.count), pipe.burst);
  }
}

void Core::AttachHleHook(int (*hook)(CPUState *cpu, u32 address)) {
  using SetHook = void (*)(int (*)(CPUState *, u32));
  // TimedHle publishes the timebase before every replaced call and, with GP7_PROFILE, times it.
  m_hle_hook = hook;
  if (hook)
    hook = TimedHle;
  const auto attach = [hook](void *symbol, const char *what) {
    if (symbol)
      reinterpret_cast<SetHook>(symbol)(hook);
    else
      std::fprintf(stderr, "[hle] %s can't call host functions; build it again\n", what);
  };
  attach(m_library.GetSymbolAddress("ppc_set_hle_hook"), "the recompiled module");
  m_overlays.ForEachLoadedLibrary([&attach](const Common::DynamicLibrary &lib, const char *what) {
    attach(lib.GetSymbolAddress("ppc_set_hle_hook"), what);
  });
}

void Core::SetTimeBase(u64 ticks) {
  StopLocalJumps();
  m_tb_start = ticks - m_cycles / kTimerRatio;
  m_cpu.timebase = ticks;
  m_tb_stale = false;
}

void Core::ExecutableReloaded() {
  StopLocalJumps();
  std::fill(m_chunk_state.begin(), m_chunk_state.end(), kUnverified);
  m_chunk_hashes.assign(m_module->chunk_hashes, m_module->chunk_hashes + m_module->num_chunk_ranges);
  m_overlays.Reset();
  m_overlays.PatchMain(Ram(), RamSize());
}

void Core::InvalidateCode(u32 address, u32 length) {
  StopLocalJumps();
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

namespace {
thread_local bool t_guest_thread = false;  // set by Run
}

// A local jump (DolRecomp's jump tables) starts a new segment of the dispatch the way a
// new dispatch would: it adds the cycles spent so far to cpu.cycle_budget and resets the
// downcount. Whatever reads the clock or can change what happens at the next dispatch
// boundary (hooks, scheduling, interrupts, code invalidation) calls this first, so the
// clock is where it would be without the jump and the rest of the dispatch stays put.
inline void Core::StopLocalJumpsHere() {
  const s64 carried = m_cpu.cycle_budget - m_budget_base;
  if (carried > 0)
    m_cycles += static_cast<u64>(carried);
  m_cpu.cycle_budget = 0;
  m_budget_base = 0;
}

void Core::StopLocalJumps() {
  if (t_guest_thread)
    StopLocalJumpsHere();
}

// Before a dispatch: the module may jump locally while the dispatch has spent fewer
// cycles than are left before the next event or the time limit (no boundary in between
// would have done anything). Posted events and timebase/overlay dispatches get 0.
void Core::SetLocalBudget(u64 limit) {
  s64 budget = 0;
  if (m_local_jumps && !m_has_posted.load(std::memory_order_relaxed)) {
    u64 horizon = limit;
    if (!m_events.empty() && m_events.front().when < horizon)
      horizon = m_events.front().when;
    if (horizon > m_cycles)
      budget = -static_cast<s64>(std::min<u64>(horizon - m_cycles, u64{1} << 62));
  }
  m_cpu.cycle_budget = budget;
  m_budget_base = budget;
}

u64 Core::Cycles() {
  StopLocalJumps();
  return m_cycles;
}

// The generated code leaves its back-edge check to the downcount (it returns
// at -256), so this mustn't reset it in the middle of a dispatch.
inline void Core::ChargeCycles() {
  const s64 spent = -m_cpu.downcount;
  if (spent > m_credited) {
    m_cycles += static_cast<u64>(spent - m_credited);
    m_credited = spent;
  }
}

void Core::Flush() {
  StopLocalJumpsHere();
  ChargeCycles();
  m_cpu.timebase = m_tb_start + m_cycles / kTimerRatio;
  m_tb_stale = false;
}

// cpu->timebase is always tb_start + cycles / 12, but EndDispatch (millions of times a
// second) leaves it behind m_cycles; whatever can read the field itself (a chunk with an
// mftb, an overlay, a replaced function) publishes it first, the hooks via Flush.
void Core::PublishTimebase() {
  if (m_tb_stale) {
    m_cpu.timebase = m_tb_start + m_cycles / kTimerRatio;
    m_tb_stale = false;
  }
}

void Core::EndDispatch() {
  StopLocalJumpsHere();
  if (m_cpu.downcount >= 0 && m_credited == 0)
    m_cpu.downcount = -1;  // every dispatch costs at least one cycle
  ChargeCycles();
  m_tb_stale = true;
  m_cpu.downcount = 0;
  m_credited = 0;
}

void Core::Schedule(s64 cycles, Callback callback, void *context, u64 userdata) {
  StopLocalJumps();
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
  StopLocalJumps();
  const auto before = m_events.size();
  std::erase_if(m_events, [&](const Event &e) {
    return e.callback == callback && e.context == context;
  });
  if (m_events.size() != before)
    std::make_heap(m_events.begin(), m_events.end(), [](auto &a, auto &b) { return Earlier(a, b); });
}

void Core::RegisterEventId(u32 id, Callback callback, void *context) {
  for (EventBinding &b : m_event_bindings) {
    if (b.callback == callback && b.context == context) {
      b.id = id;
      return;
    }
  }
  m_event_bindings.push_back({id, callback, context});
}

u32 Core::EventIdFor(Callback callback, void *context) const {
  for (const EventBinding &b : m_event_bindings) {
    if (b.callback == callback && b.context == context)
      return b.id;
  }
  return 0;
}

const Core::EventBinding *Core::BindingForId(u32 id) const {
  if (id == 0 || id == event_id::kSkip)
    return nullptr;
  for (const EventBinding &b : m_event_bindings) {
    if (b.id == id)
      return &b;
  }
  return nullptr;
}

void Core::DrainPostedEvents() {
  if (!m_has_posted.load(std::memory_order_acquire))
    return;
  std::vector<Event> posted;
  {
    const std::lock_guard lock(m_posted_mutex);
    posted.swap(m_posted);
    m_has_posted.store(false, std::memory_order_relaxed);
  }
  ++m_event_runs;
  for (const Event &e : posted)
    Schedule(static_cast<s64>(e.when), e.callback, e.context, e.userdata);
}

void Core::RunDueEvents() {
  DrainPostedEvents();
  while (!m_events.empty() && m_events.front().when <= m_cycles) {
    std::pop_heap(m_events.begin(), m_events.end(), [](auto &a, auto &b) { return Earlier(a, b); });
    const Event e = m_events.back();
    m_events.pop_back();
    ++m_event_runs;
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
  StopLocalJumps();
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

// Stores to the gather pipe page append straight to the pipe buffer from the module's
// memory writes (GXRuntime cpu.h) and only call into the video code when 32 bytes are
// queued. GP7_SLOW_GATHER_PIPE=1 keeps every store on HookWrite -> VideoPort::PipeWrite.
// A module or overlay library without ppc_set_gather_pipe keeps the slow path as well.
void Core::SetVideo(VideoPort *video) {
  m_video = video;
  using SetPipe = void (*)(u8 *, u64 *, void (*)());
  const char *slow = std::getenv("GP7_SLOW_GATHER_PIPE");
  VideoPort::GatherPipeFast pipe;
  if (video && !(slow && *slow && *slow != '0'))
    pipe = video->GatherPipe();
  static_assert(sizeof(size_t) == sizeof(u64), "the module counts pipe bytes in a u64");
  const auto attach = [&pipe](void *symbol) {
    if (symbol)
      reinterpret_cast<SetPipe>(symbol)(pipe.base, reinterpret_cast<u64 *>(pipe.count), pipe.burst);
  };
  attach(m_library.GetSymbolAddress("ppc_set_gather_pipe"));
  m_overlays.ForEachLoadedLibrary([&attach](const Common::DynamicLibrary &lib, const char *) {
    attach(lib.GetSymbolAddress("ppc_set_gather_pipe"));
  });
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

// Whether any word of the code could be an instruction that reads the timebase by itself
// (mftb, mfspr TBL/TBU, and the writes too): the generated code reads cpu->timebase without
// a hook. Data words that look like one only cost a publish.
bool Core::ReadsTimebase(const u8 *bytes, u32 length) {
  for (u32 i = 0; i + 4 <= length; i += 4) {
    const u32 w = u32{bytes[i]} << 24 | u32{bytes[i + 1]} << 16 | u32{bytes[i + 2]} << 8 | bytes[i + 3];
    if (w >> 26 != 31)
      continue;
    const u32 xo = (w >> 1) & 0x3FF;
    if (xo == 371)  // mftb
      return true;
    if (xo == 339 || xo == 467) {  // mfspr, mtspr
      const u32 spr = ((w >> 16) & 0x1F) | ((w >> 11) & 0x1F) << 5;
      if (spr == 268 || spr == 269 || spr == 284 || spr == 285)
        return true;
    }
  }
  return false;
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
  m_chunk_state[index] = hash == m_chunk_hashes[index]
                             ? (ReadsTimebase(bytes, chunk.end - chunk.start) ? kVerifiedTb : kVerified)
                             : kFailed;
  if (m_chunk_state[index] == kFailed && !m_overlays.HasPatchedCode(chunk.start))
    std::fprintf(stderr, "[native] code at 0x%08X-0x%08X differs from the module\n", chunk.start,
                 chunk.end);
}

// The common case (a verified chunk of the main DOL) stays small enough to inline into Run.
inline bool Core::Dispatch(u32 pc) {
  const int index = ChunkIndex(pc);  // -1 below 0x80000000: outside every chunk
  if (index >= 0) [[likely]] {
    const u8 state = m_chunk_state[index];
    if (state == kVerified) [[likely]]
      return m_module->dispatch(&m_cpu, pc) != 0;
    if (state == kVerifiedTb) {
      StopLocalJumpsHere();  // the chunk's timebase reads see the dispatch's start
      PublishTimebase();
      return m_module->dispatch(&m_cpu, pc) != 0;
    }
  }
  StopLocalJumpsHere();
  return DispatchSlow(pc, index);
}

bool Core::DispatchSlow(u32 pc, int index) {
  if (index >= 0) {
    if (m_chunk_state[index] == kUnverified) {
      const auto t0 = m_profile.on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
      VerifyChunk(static_cast<u32>(index));
      if (m_profile.on)
        AddProfileTime(&Profile::verify, &FieldProfile::verify,
                       std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    const u8 state = m_chunk_state[index];
    if (state == kVerified || state == kVerifiedTb) {
      if (state == kVerifiedTb)
        PublishTimebase();
      return m_module->dispatch(&m_cpu, pc) != 0;
    }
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
  if (lookup != StaticRecompOverlays::Lookup::Dispatchable)
    return false;
  PublishTimebase();  // the overlays aren't scanned for timebase reads
  if (!m_overlays.Dispatch(&m_cpu, pc))
    return false;
  ++m_overlay_dispatches;
  return true;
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
  m_pc_sample_count = 0;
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
  // GP7_PROFILE_WINDOW: seconds of real time per summary line (default 5).
  static const double window_seconds = [] {
    const char *s = std::getenv("GP7_PROFILE_WINDOW");
    const double value = s && *s ? std::atof(s) : 5.0;
    return value > 0 ? value : 5.0;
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
  if (total >= window_seconds) {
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
      // Cycles each: run cycles only, without those the poll skip added.
      const u64 skipped = m_poll_skipped_cycles - m_window_poll_cycles;
      std::fprintf(stderr,
                   "[profile]   %.2f M dispatches/s, %.0f guest cycles each; poll skips %llu, %.2f guest s; "
                   "most sampled guest pcs:",
                   (m_dispatches - m_window_dispatches) / total / 1e6,
                   static_cast<double>(m_cycles - m_window_cycles - skipped) /
                       static_cast<double>(std::max<u64>(m_dispatches - m_window_dispatches, 1)),
                   static_cast<unsigned long long>(m_poll_skips - m_window_poll_skips),
                   static_cast<double>(skipped) / kCyclesPerSecond);
      m_window_dispatches = m_dispatches;
      m_window_cycles = m_cycles;
      m_window_poll_skips = m_poll_skips;
      m_window_poll_cycles = m_poll_skipped_cycles;
      for (std::size_t i = 0; i < top.size() && i < 4; ++i)
        std::fprintf(stderr, " 0x%08X %.0f%%", top[i].first, 100.0 * top[i].second / std::max<u64>(samples, 1));
      std::fprintf(stderr, "\n");
      m_window_pc_samples.clear();
    }
    if (p.idle_waits)
      std::fprintf(stderr,
                   "[profile]   idle GPU syncs %llu, %llu of them delivered a GPU interrupt (%.0f%% of the "
                   "idle GPU time)\n",
                   static_cast<unsigned long long>(p.idle_waits),
                   static_cast<unsigned long long>(p.idle_waits_irq),
                   p.idle_wait > 0 ? 100 * p.idle_wait_irq / p.idle_wait : 0.0);
    p = Profile{};
    p.on = true;
    p.start = p.last_field = now;
    p.fields = 1;
  }
}

void Core::ReportStuck(const char *why) {
  std::unordered_map<u32, u32> counts;
  for (u32 i = 0; i < std::min(m_pc_sample_count, kPcSamples); ++i)
    ++counts[m_pc_ring[i]];
  std::vector<std::pair<u32, u32>> top(counts.begin(), counts.end());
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

// ---- poll skip --------------------------------------------------------------
//
// While the game reads a file, its disc code busy-waits for the read. There are
// two kinds of loop. The reader around 0x80007100 (128 KiB pieces with
// DVDReadAsyncPrio) waits for its callback (0x80006FCC) to set a flag and calls
// 0x800075B0 in between, which calls DVDGetDriveStatus and stores and prints the
// status when it changed:
//
//   800071C0  bl    0x800075B0        ; s = DVDGetDriveStatus(); if (s != last) { last = s; print }
//   800071C4  lwz   r0, -29956(r13)   ; the callback's flag
//   800071C8  cmpwi r0, 0
//   800071CC  beq   0x800071C0
//
// Four other readers (0x80009C50, 0x80009DAC, 0x8000A0B4, 0x8000A324) wait for
// their command block on the stack:
//
//   loop:  lwz   r0, -29952(r13)      ; if (flag) 0x8000E864();
//          cmpwi r0, 0
//          beq   +8
//          bl    0x8000E864
//          addi  r3, r1, <block>
//          bl    0x800ABDAC           ; DVDGetCommandBlockStatus(block)
//          cmpwi r3, 0
//          bne   loop
//
// A dispatch goes on inside its chunk, so each iteration has exactly one dispatch
// that starts in the status function (another chunk) with the loop's return
// address in lr. If there the loop's code is the known one and the rest of the
// iteration would find the same answer (the status unchanged and the flag clear;
// the block still busy and the flag clear), an iteration does nothing but store
// the same registers to its own stack frames, and only an event can change that:
// the read's completion (DI interrupt, then the callback), a VI or timer
// interrupt (which may switch threads), a GPU-thread event. The disc reader's
// own thread only fills a host buffer; the guest RAM is written in the completion
// event. So when one iteration ran from that point back to it with no event and
// no interrupt, left every register as it was and the loop still waits, each
// following iteration does the same in the same number of cycles until the next
// event. The skip then adds as many whole iterations to the clock as end before
// the next event (or the run's limit), so that event comes at the same cycle and
// at the same place in the loop as without the skip. RAM, registers, events,
// interrupts and their order are the same as without it; only the host's work
// for those iterations is left out. It decides on guest state and the guest
// clock only, so it is the same on every machine.
namespace {

enum PollKind : u8 { kPollStatusWatch = 0, kPollBlockWait = 1 };

u32 EncodeBl(u32 source, u32 target) {
  return 0x48000001u | ((target - source) & 0x03FFFFFCu);
}

u32 EncodeLwzR13(u32 rd, s32 offset) {
  return 0x800D0000u | (rd << 21) | (static_cast<u32>(offset) & 0xFFFFu);
}

void EncodeLisAddi(u32 rd_lis, u32 rd_addi, u32 address, u32 &out_lis, u32 &out_addi) {
  const u32 lo = address & 0xFFFFu;
  const u32 hi = ((address >> 16) + (lo >= 0x8000u ? 1u : 0u)) & 0xFFFFu;
  out_lis = 0x3C000000u | (rd_lis << 21) | hi;
  out_addi = 0x38000000u | (rd_addi << 21) | (rd_lis << 16) | lo;
}

constexpr u64 kPollMaxDispatches = 64;  // an iteration takes about 5 to 11

} // namespace

void Core::InitRegionCache() {
  const mp7::Region &reg = mp7::ActiveRegion();
  m_region_core = reg.core;
  m_dvd_low_read_pc = reg.disc.dvd_low_read;
  const mp7::Region::Core &c = m_region_core;

  const PollCodeBuf disable_irqs{
      c.os_disable_interrupts, {0x7C6000A6, 0x5464045E, 0x7C800124, 0x54638FFE, 0x4E800020}};
  const PollCodeBuf restore_irqs{c.os_restore_interrupts,
                                 {0x2C030000, 0x7C8000A6, 0x4182000C, 0x60858000, 0x48000008,
                                  0x5485045E, 0x7CA00124, 0x54838FFE, 0x4E800020}};

  const PollCodeBuf watch_loop{
      c.watch_loop,
      {EncodeBl(c.watch_loop, c.status_watch), EncodeLwzR13(0, c.poll_watch_callback_flag),
       0x2C000000, 0x4182FFF4}};

  u32 sw_lis = 0, sw_addi = 0;
  EncodeLisAddi(3, 31, c.status_watch_table, sw_lis, sw_addi);
  const PollCodeBuf status_watch{
      c.status_watch,
      {0x9421FFF0, 0x7C0802A6, 0x90010014, 0x93E1000C, 0x93C10008, sw_lis, sw_addi,
       EncodeBl(c.status_watch + 28, c.dvd_get_drive_status), 0x7C7E1B78,
       EncodeLwzR13(0, c.poll_watch_last_status), 0x7C1E0000, 0x41820078}};

  const PollCodeBuf status_watch_end{
      c.status_watch_end, {0x83E1000C, 0x83C10008, 0x80010014, 0x7C0803A6, 0x38210010, 0x4E800020}};

  u32 dummy_lis = 0, dummy_addi = 0;
  EncodeLisAddi(3, 0, c.dummy_command_block, dummy_lis, dummy_addi);
  const u32 ds = c.dvd_get_drive_status;
  const PollCodeBuf get_drive_status{
      ds,
      {0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x93C10010,
       EncodeBl(ds + 20, c.os_disable_interrupts), EncodeLwzR13(0, c.poll_dvd_fatal), 0x3BC30000,
       0x2C000000, 0x4182000C, 0x3BE0FFFF, 0x4800005C, EncodeLwzR13(0, c.poll_dvd_pausing),
       0x2C000000, 0x4182000C, 0x3BE00008, 0x48000048, EncodeLwzR13(31, c.poll_dvd_executing),
       0x281F0000, 0x4082000C, 0x3BE00000, 0x48000034, dummy_lis, dummy_addi, 0x7C1F0040,
       0x4082000C, 0x3BE00000, 0x4800001C, EncodeBl(ds + 112, c.os_disable_interrupts), 0x83FF000C,
       0x2C1F0003, 0x40820008, 0x3BE00001, EncodeBl(ds + 132, c.os_restore_interrupts), 0x7FC3F378,
       EncodeBl(ds + 140, c.os_restore_interrupts), 0x7FE3FB78, 0x8001001C, 0x83E10014, 0x83C10010,
       0x38210018, 0x7C0803A6, 0x4E800020}};

  const u32 bs = c.dvd_get_command_block_status;
  const PollCodeBuf block_status{
      bs,
      {0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x7C7F1B78,
       EncodeBl(bs + 20, c.os_disable_interrupts), 0x801F000C, 0x2C000003, 0x4082000C, 0x3BE00001,
       0x48000008, 0x7C1F0378, EncodeBl(bs + 48, c.os_restore_interrupts), 0x7FE3FB78, 0x8001001C,
       0x83E10014, 0x38210018, 0x7C0803A6, 0x4E800020}};

  auto make_block_wait = [&](u32 wait_addr, u32 lr, u32 block) -> PollLoopBuf {
    const PollCodeBuf wait_code{
        wait_addr,
        {EncodeLwzR13(0, c.poll_block_wait_flag), 0x2C000000, 0x41820008,
         EncodeBl(wait_addr + 12, c.block_wait_helper), 0x38610000u | block,
         EncodeBl(wait_addr + 20, bs), 0x2C030000, 0x4082FFE4}};
    return {kPollBlockWait, bs, lr, block, {wait_code, block_status, disable_irqs, restore_irqs}, false};
  };

  m_poll_loops = {{
      {kPollStatusWatch,
       ds,
       c.status_watch_lr,
       0,
       {watch_loop, status_watch, status_watch_end, get_drive_status, disable_irqs, restore_irqs},
       false},
      make_block_wait(c.wait_9c50, c.wait_9c50_lr, 108),
      make_block_wait(c.wait_9dac, c.wait_9dac_lr, 108),
      make_block_wait(c.wait_a0b4, c.wait_a0b4_lr, 64),
      make_block_wait(c.wait_a324, c.wait_a324_lr, 104),
  }};
}

bool Core::ReadGuest32(u32 ea, u32 &value) {
  const u8 *p = RamAt(Physical(ea), 4);
  if (!p)
    return false;
  value = static_cast<u32>(LoadBig(p, 4));
  return true;
}

// True if a dispatch at the current pc and lr is the one of a known poll loop's
// iteration, the code is that loop's and the rest of the iteration would find
// the same answer as now (the status functions done on RAM).
bool Core::PollLoopWaiting() {
  PollLoopBuf *loop = nullptr;
  for (PollLoopBuf &l : m_poll_loops) {
    if (l.pc == m_cpu.pc && l.lr == m_cpu.lr) {
      loop = &l;
      break;
    }
  }
  if (!loop)
    return false;
  for (const PollCodeBuf &code : loop->code) {
    for (u32 i = 0; i < code.words.size(); ++i) {
      u32 word = 0;
      if (!ReadGuest32(code.address + 4 * i, word) || word != code.words[i]) {
        if (!loop->mismatch_logged) {
          loop->mismatch_logged = true;
          std::fprintf(stderr,
                       "[native] poll-skip pattern mismatch at 0x%08X (pc 0x%08X lr 0x%08X): "
                       "expected 0x%08X, got 0x%08X (region %s)\n",
                       code.address + 4 * i, m_cpu.pc, m_cpu.lr, code.words[i], word,
                       mp7::ActiveRegion().id);
        }
        return false;
      }
    }
  }
  const u32 r1 = m_cpu.gpr[1], r13 = m_cpu.gpr[13];
  const mp7::Region::Core &c = m_region_core;
  if (loop->kind == kPollBlockWait) {
    // In the loop's frame: r3 = r1 + block; it goes on while the block's state
    // (DVDGetCommandBlockStatus: COPYING reads as BUSY) isn't DVD_STATE_END.
    u32 flag, state;
    return m_cpu.gpr[3] == r1 + loop->block &&
           ReadGuest32(r13 + static_cast<u32>(c.poll_block_wait_flag), flag) && flag == 0 &&
           ReadGuest32(m_cpu.gpr[3] + 12, state) && state != 0;
  }
  u32 caller;  // status_watch's frame: stwu r1, -16(r1); stw r0, 20(r1)
  if (!ReadGuest32(r1 + 20, caller) || caller != c.watch_loop_return)
    return false;
  u32 flag, last, fatal, pausing, executing;
  if (!ReadGuest32(r13 + static_cast<u32>(c.poll_watch_callback_flag), flag) || flag != 0 ||
      !ReadGuest32(r13 + static_cast<u32>(c.poll_watch_last_status), last) ||
      !ReadGuest32(r13 + static_cast<u32>(c.poll_dvd_fatal), fatal) ||
      !ReadGuest32(r13 + static_cast<u32>(c.poll_dvd_pausing), pausing) ||
      !ReadGuest32(r13 + static_cast<u32>(c.poll_dvd_executing), executing))
    return false;
  u32 status;
  if (fatal != 0)
    status = 0xFFFFFFFFu;  // DVD_STATE_FATAL_ERROR
  else if (pausing != 0)
    status = 8;  // DVD_STATE_PAUSING
  else if (executing == 0 || executing == c.dummy_command_block)
    status = 0;  // DVD_STATE_END
  else {
    u32 state;
    if (!ReadGuest32(executing + 12, state))
      return false;
    status = state == 3 ? 1 : state;  // DVDGetCommandBlockStatus: COPYING reads as BUSY
  }
  return status == last;
}

void Core::SavePollRegs(PollRegs &regs) const {
  static_assert(offsetof(CPUState, gpr) == 0);
  const auto *cpu = reinterpret_cast<const u8 *>(&m_cpu);
  std::memcpy(regs.core, cpu, sizeof(regs.core));
  std::memcpy(regs.rest, cpu + offsetof(CPUState, sr), sizeof(regs.rest));
  regs.reserve_addr = m_cpu.reserve_addr;
  regs.reserve_valid = m_cpu.reserve_valid;
}

// Before an idle or poll skip: the idle hook lets the GPU thread catch up (with a GPU
// thread, gp7video::FlushGpu). It has to: MP7 sleeps in GXWaitDrawDone every frame
// (Hu3DExec), and skipping ahead without it would deliver the PE finish later in guest
// time than the guest's wait for it. GP7_PROFILE counts how often the wait delivered an
// interrupt.
void Core::RunIdleHook() {
  if (!m_idle_hook)
    return;
  const auto t0 = std::chrono::steady_clock::now();
  m_idle_hook(m_idle_hook_context);
  if (!m_profile.on)
    return;
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  AddProfileTime(&Profile::idle_wait, &FieldProfile::idle_wait, seconds);
  ++m_profile.idle_waits;
  if (m_has_posted.load(std::memory_order_acquire)) {
    ++m_profile.idle_waits_irq;
    m_profile.idle_wait_irq += seconds;
  }
}

void Core::PollSkip(u64 limit) {
  if (!PollLoopWaiting()) {
    m_poll.valid = false;
    return;
  }
  const u64 marks = m_event_runs + m_interrupts;
  PollRegs regs;
  SavePollRegs(regs);
  PollState &last = m_poll;
  const bool same_iteration =
      last.valid && last.marks == marks && m_cycles > last.cycles &&
      m_dispatches - last.dispatches <= kPollMaxDispatches &&
      std::memcmp(regs.core, last.regs.core, sizeof(regs.core)) == 0 &&
      std::memcmp(regs.rest, last.regs.rest, sizeof(regs.rest)) == 0 &&
      regs.reserve_addr == last.regs.reserve_addr && regs.reserve_valid == last.regs.reserve_valid;
  // Nothing pending that the next dispatch would take, and an event to wait for.
  const bool quiet = !(m_cause & m_mask & 0xFFFF) && !m_dec_pending && !m_events.empty() &&
                     !m_has_posted.load(std::memory_order_acquire);
  if (same_iteration && quiet) {
    const u64 period = m_cycles - last.cycles;
    const u64 bound = std::min(m_events.front().when, limit);
    if (bound > m_cycles + period) {
      // As the idle skip: the GPU thread finishes first, and if that posted an
      // event, it comes now instead of after the skip.
      RunIdleHook();
      if (!m_has_posted.load(std::memory_order_acquire)) {
        // The last skipped iteration ends before `bound`, as its every dispatch would.
        const u64 skipped = (bound - 1 - m_cycles) / period * period;
        m_cycles += skipped;
        m_tb_stale = true;
        ++m_poll_skips;
        m_poll_skipped_cycles += skipped;
      }
    }
  }
  last.valid = true;
  last.cycles = m_cycles;
  last.marks = marks;
  last.dispatches = m_dispatches;
  last.regs = regs;
}

int Core::Run(const RunOptions &options) {
  InitRegionCache();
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
  const bool poll_skip = m_options.poll_skip;
  const u32 idle_pc = m_options.idle_pc ? m_options.idle_pc : m_region_core.idle_pc;
  const u32 get_drive_status_pc = m_region_core.dvd_get_drive_status;
  const u32 block_status_pc = m_region_core.dvd_get_command_block_status;
  t_guest_thread = true;
  if (const char *off = std::getenv("GP7_NO_LOCAL_JUMPS"); off && *off && *off != '0')
    m_local_jumps = false;
  while (!m_stop && m_cycles < limit) {
    if (m_state_action) [[unlikely]] {
      m_state_action = false;
      if (m_state_hook)
        m_state_hook(m_state_hook_context);
      if (m_stop || m_cycles >= limit)
        break;
    }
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
      m_pc_ring[m_pc_sample_count++ % kPcSamples] = pc;
      if (m_profile.on)
        ++m_window_pc_samples[pc];
    }
    SetLocalBudget(limit);
    if (!Dispatch(pc)) {
      if (m_stop)  // cancelled while waiting for an on-demand pack
        break;
      // main() puts this line in Logs/native-miss-<time>.txt (HostLog::WriteMissReport).
      const int chunk = pc >= 0x80000000u ? ChunkIndex(pc) : -1;
      const char *where = "outside the main DOL and every recompiled REL";
      if (chunk >= 0)
        where = (m_chunk_state[chunk] == kVerified || m_chunk_state[chunk] == kVerifiedTb) ? "the main DOL (no function there)"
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
    if (poll_skip && (m_cpu.pc == get_drive_status_pc || m_cpu.pc == block_status_pc))
      PollSkip(limit);
    if (m_cpu.pc == idle_pc && !m_events.empty() && m_events.front().when > m_cycles &&
        !m_has_posted.load(std::memory_order_acquire)) {
      RunIdleHook();
      // The GPU thread may have posted an interrupt event (PE finish/token, CP) while
      // flushing; if so, deliver it at the current cycle instead of skipping ahead.
      if (!m_has_posted.load(std::memory_order_acquire)) {
        m_cycles = std::min(m_events.front().when, limit);
        m_tb_stale = true;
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
               "interrupts, %llu idle skips, %llu poll skips (%.2f guest s), %llu odd "
               "instructions; pc 0x%08X\n",
               static_cast<double>(m_cycles) / kCyclesPerSecond,
               static_cast<unsigned long long>(m_fields),
               static_cast<unsigned long long>(m_dispatches),
               static_cast<unsigned long long>(m_overlay_dispatches),
               static_cast<unsigned long long>(m_interrupts),
               static_cast<unsigned long long>(m_idle_skips),
               static_cast<unsigned long long>(m_poll_skips),
               static_cast<double>(m_poll_skipped_cycles) / kCyclesPerSecond,
               static_cast<unsigned long long>(m_fallbacks), m_cpu.pc);
  ReportStuck("where the guest was in the last field");
  m_overlays.PrintStats();
}

namespace {

constexpr u32 kMaxSavedEvents = 4096;

void WriteCpuState(StateWriter &w, const CPUState &cpu) {
  for (u32 v : cpu.gpr) w.WriteU32(v);
  for (f64 v : cpu.fpr) w.WriteF64(v);
  for (f64 v : cpu.ps1) w.WriteF64(v);
  w.WriteU32(cpu.pc);
  w.WriteU32(cpu.lr);
  w.WriteU32(cpu.ctr);
  w.WriteU32(cpu.cr);
  w.WriteU32(cpu.xer);
  w.WriteU32(cpu.fpscr);
  w.WriteU32(cpu.msr);
  w.WriteU32(cpu.srr0);
  w.WriteU32(cpu.srr1);
  w.WriteU32(cpu.dar);
  w.WriteU32(cpu.dsisr);
  w.WriteU32(cpu.ear);
  w.WriteU32(cpu.hid2);
  w.WriteU64(cpu.timebase);
  for (u32 v : cpu.sr) w.WriteU32(v);
  for (u32 v : cpu.gqr) w.WriteU32(v);
  w.WriteU32(cpu.exception);
  w.WriteU32(cpu.program_exception);
  w.WriteU32(cpu.tlb_last_vps);
  w.WriteU32(cpu.tlb_last_index);
  w.WriteU32(cpu.tlb_invalidate_count);
  w.WriteU32(cpu.external_addr);
  w.WriteU32(cpu.external_value);
  w.WriteU8(cpu.external_rid);
  w.WriteU8(cpu.external_read_count);
  w.WriteU8(cpu.external_write_count);
  w.WriteU32(cpu.reserve_addr);
  w.WriteBool(cpu.reserve_valid);
  for (u32 v : cpu.locked_cache_tag) w.WriteU32(v);
  for (bool v : cpu.locked_cache_valid) w.WriteBool(v);
}

bool ReadCpuState(StateReader &r, CPUState *cpu) {
  CPUState tmp{};
  for (u32 &v : tmp.gpr) if (!r.ReadU32(v)) return false;
  for (f64 &v : tmp.fpr) if (!r.ReadF64(v)) return false;
  for (f64 &v : tmp.ps1) if (!r.ReadF64(v)) return false;
  if (!r.ReadU32(tmp.pc) || !r.ReadU32(tmp.lr) || !r.ReadU32(tmp.ctr) || !r.ReadU32(tmp.cr) ||
      !r.ReadU32(tmp.xer) || !r.ReadU32(tmp.fpscr) || !r.ReadU32(tmp.msr) || !r.ReadU32(tmp.srr0) ||
      !r.ReadU32(tmp.srr1) || !r.ReadU32(tmp.dar) || !r.ReadU32(tmp.dsisr) || !r.ReadU32(tmp.ear) ||
      !r.ReadU32(tmp.hid2) || !r.ReadU64(tmp.timebase))
    return false;
  for (u32 &v : tmp.sr) if (!r.ReadU32(v)) return false;
  for (u32 &v : tmp.gqr) if (!r.ReadU32(v)) return false;
  if (!r.ReadU32(tmp.exception) || !r.ReadU32(tmp.program_exception) ||
      !r.ReadU32(tmp.tlb_last_vps) || !r.ReadU32(tmp.tlb_last_index) ||
      !r.ReadU32(tmp.tlb_invalidate_count) || !r.ReadU32(tmp.external_addr) ||
      !r.ReadU32(tmp.external_value) || !r.ReadU8(tmp.external_rid) ||
      !r.ReadU8(tmp.external_read_count) || !r.ReadU8(tmp.external_write_count) ||
      !r.ReadU32(tmp.reserve_addr) || !r.ReadBool(tmp.reserve_valid))
    return false;
  for (u32 &v : tmp.locked_cache_tag) if (!r.ReadU32(v)) return false;
  for (bool &v : tmp.locked_cache_valid) if (!r.ReadBool(v)) return false;

  if (cpu) {
    // Copy only architectural fields; preserve host pointers (ram, external_*, spr_*, etc.).
    std::memcpy(cpu->gpr, tmp.gpr, sizeof(tmp.gpr));
    std::memcpy(cpu->fpr, tmp.fpr, sizeof(tmp.fpr));
    std::memcpy(cpu->ps1, tmp.ps1, sizeof(tmp.ps1));
    cpu->pc = tmp.pc;
    cpu->lr = tmp.lr;
    cpu->ctr = tmp.ctr;
    cpu->cr = tmp.cr;
    cpu->xer = tmp.xer;
    cpu->fpscr = tmp.fpscr;
    cpu->msr = tmp.msr;
    cpu->srr0 = tmp.srr0;
    cpu->srr1 = tmp.srr1;
    cpu->dar = tmp.dar;
    cpu->dsisr = tmp.dsisr;
    cpu->ear = tmp.ear;
    cpu->hid2 = tmp.hid2;
    cpu->timebase = tmp.timebase;
    std::memcpy(cpu->sr, tmp.sr, sizeof(tmp.sr));
    std::memcpy(cpu->gqr, tmp.gqr, sizeof(tmp.gqr));
    cpu->exception = tmp.exception;
    cpu->program_exception = tmp.program_exception;
    cpu->tlb_last_vps = tmp.tlb_last_vps;
    cpu->tlb_last_index = tmp.tlb_last_index;
    cpu->tlb_invalidate_count = tmp.tlb_invalidate_count;
    cpu->external_addr = tmp.external_addr;
    cpu->external_value = tmp.external_value;
    cpu->external_rid = tmp.external_rid;
    cpu->external_read_count = tmp.external_read_count;
    cpu->external_write_count = tmp.external_write_count;
    cpu->reserve_addr = tmp.reserve_addr;
    cpu->reserve_valid = tmp.reserve_valid;
    std::memcpy(cpu->locked_cache_tag, tmp.locked_cache_tag, sizeof(tmp.locked_cache_tag));
    std::memcpy(cpu->locked_cache_valid, tmp.locked_cache_valid, sizeof(tmp.locked_cache_valid));
    cpu->downcount = 0;
    cpu->cycle_budget = 0;
  }
  return true;
}

} // namespace

bool Core::SaveState(StateWriter &out, std::string *error) {
  PublishTimebase();
  DrainPostedEvents();

  // Check every scheduled event has a fixed ID before writing anything.
  struct SavedEvent {
    u64 when;
    u64 order;
    u32 id;
    u64 userdata;
  };
  std::vector<SavedEvent> events;
  events.reserve(m_events.size());
  for (const Event &e : m_events) {
    const u32 id = EventIdFor(e.callback, e.context);
    if (id == event_id::kSkip)
      continue;
    if (id == 0) {
      if (error)
        *error = "cannot save state: unknown scheduled event in queue";
      return false;
    }
    events.push_back({e.when, e.order, id, e.userdata});
  }
  if (events.size() > kMaxSavedEvents) {
    if (error)
      *error = "cannot save state: too many pending events";
    return false;
  }

  WriteCpuState(out, m_cpu);
  out.WriteBytes(m_locked_cache.data(), m_locked_cache.size());
  for (u32 v : m_spr)
    out.WriteU32(v);
  out.WriteU64(m_cycles);
  out.WriteU64(m_tb_start);
  out.WriteU64(m_order);
  out.WriteU32(m_cause);
  out.WriteU32(m_mask);
  out.WriteBool(m_dec_pending);
  out.WriteU32(m_dec_value);
  out.WriteU64(m_dec_cycles);
  out.WriteU64(m_fields);
  out.WriteU64(m_event_runs);
  out.WriteU32(static_cast<u32>(events.size()));
  for (const SavedEvent &e : events) {
    out.WriteU64(e.when);
    out.WriteU64(e.order);
    out.WriteU32(e.id);
    out.WriteU64(e.userdata);
  }
  return true;
}

bool Core::ValidateState(const u8 *data, std::size_t size, std::string *error) const {
  StateReader r(data, size);
  if (!ReadCpuState(r, nullptr) || !r.Skip(m_locked_cache.size()) || !r.Skip(m_spr.size() * 4)) {
    if (error)
      *error = "corrupt core section (CPU/SPR/locked cache)";
    return false;
  }
  u64 cycles = 0, tb_start = 0, order = 0, dec_cycles = 0, fields = 0, event_runs = 0;
  u32 cause = 0, mask = 0, dec_value = 0, count = 0;
  bool dec_pending = false;
  if (!r.ReadU64(cycles) || !r.ReadU64(tb_start) || !r.ReadU64(order) || !r.ReadU32(cause) ||
      !r.ReadU32(mask) || !r.ReadBool(dec_pending) || !r.ReadU32(dec_value) ||
      !r.ReadU64(dec_cycles) || !r.ReadU64(fields) || !r.ReadU64(event_runs) || !r.ReadU32(count)) {
    if (error)
      *error = "corrupt core section (timing/interrupts)";
    return false;
  }
  if (count > kMaxSavedEvents) {
    if (error)
      *error = "corrupt core section (too many events)";
    return false;
  }
  for (u32 i = 0; i < count; ++i) {
    u64 when = 0, eorder = 0, userdata = 0;
    u32 id = 0;
    if (!r.ReadU64(when) || !r.ReadU64(eorder) || !r.ReadU32(id) || !r.ReadU64(userdata)) {
      if (error)
        *error = "corrupt core section (event table truncated)";
      return false;
    }
    if (!BindingForId(id)) {
      if (error)
        *error = "save state contains an unsupported event ID (" + std::to_string(id) + ")";
      return false;
    }
  }
  if (!r.AtEnd()) {
    if (error)
      *error = "corrupt core section (trailing bytes)";
    return false;
  }
  return true;
}

bool Core::LoadState(const u8 *data, std::size_t size, std::string *error) {
  if (!ValidateState(data, size, error))
    return false;

  // Preserve host-only periodic events (e.g. dual-core AllowSleep).
  std::vector<Event> host_events;
  for (const Event &e : m_events) {
    if (EventIdFor(e.callback, e.context) == event_id::kSkip)
      host_events.push_back(e);
  }
  {
    const std::lock_guard lock(m_posted_mutex);
    m_posted.clear();
    m_has_posted.store(false, std::memory_order_relaxed);
  }

  StateReader r(data, size);
  ReadCpuState(r, &m_cpu);
  r.ReadBytes(m_locked_cache.data(), m_locked_cache.size());
  for (u32 &v : m_spr)
    r.ReadU32(v);
  r.ReadU64(m_cycles);
  r.ReadU64(m_tb_start);
  r.ReadU64(m_order);
  r.ReadU32(m_cause);
  r.ReadU32(m_mask);
  r.ReadBool(m_dec_pending);
  r.ReadU32(m_dec_value);
  r.ReadU64(m_dec_cycles);
  r.ReadU64(m_fields);
  r.ReadU64(m_event_runs);

  u32 count = 0;
  r.ReadU32(count);
  m_events.clear();
  m_events.reserve(count + host_events.size());
  for (u32 i = 0; i < count; ++i) {
    u64 when = 0, eorder = 0, userdata = 0;
    u32 id = 0;
    r.ReadU64(when);
    r.ReadU64(eorder);
    r.ReadU32(id);
    r.ReadU64(userdata);
    const EventBinding *b = BindingForId(id);
    m_events.push_back({when, eorder, b->callback, b->context, userdata});
  }
  for (Event &e : host_events) {
    e.when = m_cycles + kCyclesPerSecond / 1000;
    e.order = m_order++;
    m_events.push_back(e);
  }
  std::make_heap(m_events.begin(), m_events.end(), [](auto &a, auto &b) { return Earlier(a, b); });

  m_tb_stale = false;
  m_credited = 0;
  m_budget_base = 0;
  m_poll.valid = false;
  m_last_field_cycles = m_cycles;
  m_reported_stuck = false;
  {
    const std::lock_guard lock(m_pace_mutex);
    m_pace_started = false;
  }

  // Re-verify code chunks and re-discover loaded overlays from the restored RAM.
  if (m_module) {
    std::fill(m_chunk_state.begin(), m_chunk_state.end(), kUnverified);
    m_chunk_hashes.assign(m_module->chunk_hashes, m_module->chunk_hashes + m_module->num_chunk_ranges);
  }
  m_overlays.Reset();
  if (m_overlays.HasActivePatchSet())
    m_overlays.RefreshFromRam(Ram(), RamSize());
  if (m_module && m_module->on_state_loaded)
    m_module->on_state_loaded(&m_cpu);
  return true;
}

} // namespace gp7
