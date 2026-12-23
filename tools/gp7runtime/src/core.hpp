// The native machine: CPU state for the recompiled code, one guest clock, the
// event queue, PI interrupts, decrementer, register windows and the dispatcher
// for the main module and the overlay library.
#pragma once

#include <array>
#include <cstddef>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "Common/DynamicLibrary.h"
#include "Core/PowerPC/StaticRecomp/StaticRecompABI.h"
#include "Core/PowerPC/StaticRecomp/StaticRecompOverlays.h"
#include "gp7runtime/machine.hpp"
#include "gp7runtime/state_io.hpp"
#include "gp7runtime/video_port.hpp"
#include "mp7_region.hpp"

namespace gp7 {

struct RunOptions {
  bool deterministic = false;
  // Guest seconds before the run stops; 0 = no limit.
  double seconds = 0;
  // Sleep to real time at each VI field (off when deterministic or headless tests).
  bool pace = false;
  // Guest seconds without a VI interrupt being handled before the watchdog reports.
  double watchdog_seconds = 2;
  // 0 = use mp7::ActiveRegion().core.idle_pc.
  u32 idle_pc = 0;
  // Skip whole iterations of the game's disc poll loops while they wait for a
  // read (core.cpp, "poll skip"). Guest state stays exactly as without it.
  bool poll_skip = true;
};

class Core final : public Machine {
public:
  Core();
  ~Core() override;

  // The main module (gGP7E01_recomp.dll) and the overlay library. False, with a
  // line on stderr, if the module can't be used.
  // patch_set: a patch set of the overlay library to turn on ("16:9 Widescreen"), or empty.
  bool LoadModule(const std::string &path, const std::string &overlays,
                  const std::string &patch_set = {});
  bool HasPatchSet(const std::string &patch_set) const;
  bool SetPatchSet(const std::string &patch_set);
  const StaticRecompModuleDesc *Module() const { return m_module; }

  CPUState &Cpu() { return m_cpu; }
  // Gives the module and the overlay library (and any packs loaded later) the hook
  // for the replaced functions.
  void AttachHleHook(int (*hook)(CPUState *cpu, u32 address));
  void SetVideo(VideoPort *video);
  // Called when a linked REL's pack is missing or cannot be loaded.
  void SetEnsurePackCallback(StaticRecompOverlays::EnsurePackCallback callback) {
    m_overlays.SetEnsurePackCallback(std::move(callback));
  }
  // Device registers at the console's interrupt controller (PI); see devices.cpp.
  u32 &InterruptCause() { return m_cause; }
  u32 &InterruptMask() { return m_mask; }
  void UpdateInterrupts();

  // The time base at boot (in ticks of 1/40.5 MHz).
  void SetTimeBase(u64 ticks);
  // After the main program was loaded again (restart HLE) or patched.
  void ExecutableReloaded();
  // Code in RAM changed: chunks in the range are checked again before they run.
  void InvalidateCode(u32 address, u32 length);

  // Runs the guest until the limit, a stop request or a fatal miss. Returns the
  // process exit code.
  int Run(const RunOptions &options);
  void RequestStop() { m_stop = true; }
  // Counts a handled VI interrupt (the watchdog's sign of life) and paces.
  void OnField();
  // VI fields handled so far.
  u64 Fields() const { return m_fields; }
  // Called after each counted field, on the guest thread.
  void SetFieldHook(void (*hook)(void *context, u64 field), void *context) {
    m_field_hook = hook;
    m_field_hook_context = context;
  }
  // Called on the guest thread before skipping an idle loop (SyncOnSkipIdle).
  void SetIdleHook(void (*hook)(void *context), void *context) {
    m_idle_hook = hook;
    m_idle_hook_context = context;
  }
  // Called between dispatches in Core::Run when RequestStateAction() was set.
  void SetStateHook(void (*hook)(void *context), void *context) {
    m_state_hook = hook;
    m_state_hook_context = context;
  }
  void RequestStateAction() { m_state_action = true; }

  // Save-state helpers (call only between dispatches, from the state hook).
  void DrainPostedEvents();
  bool SaveState(StateWriter &out, std::string *error);
  bool ValidateState(const u8 *data, std::size_t size, std::string *error) const;
  bool LoadState(const u8 *data, std::size_t size, std::string *error);
  // True while Run() is pacing guest time to real time (not deterministic, pace enabled).
  // The "no native code at" line of the run that ended with exit code 4, else empty.
  const std::string &MissLine() const { return m_miss_line; }
  bool Pacing() const { return m_pacing.load(std::memory_order_relaxed); }
  // The host time at which guest time `cycles` is due, on the same base as the field
  // pacing (so the renderer presents each frame when its field is due). Any thread.
  std::chrono::steady_clock::time_point HostTimeForCycles(u64 cycles) const;
  void ProfileField();

  void PrintStats();

  // Machine
  u8 *Ram() override { return m_ram.data(); }
  u32 RamSize() override { return static_cast<u32>(m_ram.size()); }
  u64 Cycles() override;
  void Schedule(s64 cycles, Callback callback, void *context, u64 userdata) override;
  void Post(s64 cycles, Callback callback, void *context, u64 userdata) override;
  void Cancel(Callback callback, void *context) override;
  void RegisterEventId(u32 id, Callback callback, void *context) override;
  void SetInterrupt(u32 cause, bool asserted) override;
  void Map(u32 base, u32 size, RegisterWindow *window) override;
  bool Deterministic() override { return m_options.deterministic; }
  void Note(const char *text) override { m_note = text; }

private:
  struct Event {
    u64 when;
    u64 order;
    Callback callback;
    void *context;
    u64 userdata;
  };
  struct EventBinding {
    u32 id;
    Callback callback;
    void *context;
  };
  u32 EventIdFor(Callback callback, void *context) const;
  const EventBinding *BindingForId(u32 id) const;
  struct Window {
    u32 base;
    u32 size;
    RegisterWindow *window;
  };
  enum ChunkState : u8 { kUnverified, kVerified, kFailed, kVerifiedTb };  // Tb: has an instruction reading the timebase

  static Core &Of(CPUState *cpu) { return *static_cast<Core *>(cpu->external_user_data); }
  // The cycles the running dispatch has charged so far go to the clock.
  void Flush();
  void ChargeCycles();  // Flush without the timebase
  void PublishTimebase();
  static bool ReadsTimebase(const u8 *bytes, u32 length);
  void EndDispatch();
  // Local jump tables (DolRecomp emitter.c): cpu.cycle_budget is the downcount the
  // running dispatch may jump locally above, and gathers the cycles of the segments
  // already run. These put those cycles on the clock and stop further local jumps.
  void StopLocalJumps();      // no-op off the guest thread
  void StopLocalJumpsHere();  // guest thread only
  void SetLocalBudget(u64 limit);
  void RunDueEvents();
  void TakeException(u32 vector);
  bool Dispatch(u32 pc);
  bool DispatchSlow(u32 pc, int index);
  int ChunkIndex(u32 address) const;
  void VerifyChunk(u32 index);
  void Watchdog();
  void ReportStuck(const char *why);

  // Poll skip (core.cpp): called when a dispatch would start in a disc status function.
  void InitRegionCache();
  void PollSkip(u64 limit);
  bool PollLoopWaiting();
  bool ReadGuest32(u32 ea, u32 &value);
  struct PollCodeBuf {
    u32 address = 0;
    std::vector<u32> words;
  };
  struct PollLoopBuf {
    u8 kind = 0;  // 0 = StatusWatch, 1 = BlockWait
    u32 pc = 0, lr = 0, block = 0;
    std::vector<PollCodeBuf> code;
    bool mismatch_logged = false;
  };
  mp7::Region::Core m_region_core{};
  u32 m_dvd_low_read_pc = 0;
  std::array<PollLoopBuf, 5> m_poll_loops{};
  // The CPU registers an iteration of the loop could change (not the clock).
  struct PollRegs {
    u8 core[offsetof(CPUState, timebase)];  // gpr .. hid2
    u8 rest[offsetof(CPUState, tlb_last_vps) - offsetof(CPUState, sr)];  // sr .. program_exception
    u32 reserve_addr;
    bool reserve_valid;
  };
  void SavePollRegs(PollRegs &regs) const;
  struct PollState {
    bool valid = false;
    u64 cycles = 0, marks = 0, dispatches = 0;
    PollRegs regs{};
  } m_poll;
  u64 m_event_runs = 0;  // events run and posted batches taken: with m_interrupts, the poll skip's marks
  u64 m_poll_skips = 0, m_poll_skipped_cycles = 0;

  // Physical address of an effective one, or ~0 for none. Handles the BAT
  // setup of the console library (0x8/0xC cached/uncached) and real mode.
  u32 Physical(u32 ea) const;
  u8 *RamAt(u32 physical, u32 size);
  RegisterWindow *WindowAt(u32 physical);
  u64 ReadPhysical(u32 ea, u32 size);
  void WritePhysical(u32 ea, u64 value, u32 size);

  // Hooks of the generated code.
  static u64 HookRead(CPUState *cpu, u32 ea, u8 size);
  static void HookWrite(CPUState *cpu, u32 ea, u64 value, u8 size);
  static u32 HookRead32(CPUState *cpu, u32 ea, u8 rid);
  static void HookWrite32(CPUState *cpu, u32 ea, u32 value, u8 rid);
  static void *HookPointer(CPUState *cpu, u32 ea, u32 size);
  static u32 HookSprRead(CPUState *cpu, u16 spr, u32 cia);
  static void HookSprWrite(CPUState *cpu, u16 spr, u32 value, u32 cia);
  static void HookCache(CPUState *cpu, u8 operation, u32 ea, u32 cia);
  static void HookFallback(CPUState *cpu, u32 raw, u32 cia);

  u32 ReadDecrementer();
  void WriteDecrementer(u32 value);
  static void OnDecrementer(void *context, u64, s64);

  RunOptions m_options;
  CPUState m_cpu{};
  std::vector<u8> m_ram;
  std::array<u8, 16 * 1024> m_locked_cache{};
  std::array<u32, 1024> m_spr{};
  std::vector<Window> m_windows;
  VideoPort *m_video = nullptr;

  // Clock: cycles since boot, and the time base at boot.
  u64 m_cycles = 0;
  u64 m_tb_start = 0;
  bool m_tb_stale = false;  // m_cpu.timebase is behind m_cycles (see PublishTimebase)
  u64 m_order = 0;
  s64 m_credited = 0;  // of the running dispatch's charge, already on the clock
  s64 m_budget_base = 0;     // cpu.cycle_budget as set at the start of the dispatch
  bool m_local_jumps = true;  // GP7_NO_LOCAL_JUMPS=1: never let the module jump locally
  std::vector<Event> m_events;  // a heap by (when, order)
  std::vector<EventBinding> m_event_bindings;
  std::mutex m_posted_mutex;
  std::vector<Event> m_posted;  // from other threads; `when` is relative
  std::atomic<bool> m_has_posted{false};

  u32 m_cause = irq::kResetButtonState | irq::kVi;
  u32 m_mask = 0;
  bool m_dec_pending = false;
  u32 m_dec_value = 0xFFFFFFFF;  // at m_dec_cycles
  u64 m_dec_cycles = 0;

  Common::DynamicLibrary m_library;
  const StaticRecompModuleDesc *m_module = nullptr;
  std::vector<u8> m_chunk_state;
  std::vector<u64> m_chunk_hashes;
  // The chunk of each 32-byte granule of the module's code, so a dispatch needn't
  // search the chunk table: kNoChunk, kMixedGranule (a chunk edge inside it: search)
  // or the index. Index 0 is m_granule_base.
  static constexpr u32 kGranuleShift = 5;
  static constexpr s16 kNoChunk = -1, kMixedGranule = -2;
  std::vector<s16> m_chunk_granules;
  u32 m_granule_base = 0;
  void BuildChunkGranules();
  int SearchChunk(u32 address) const;
  StaticRecompOverlays m_overlays;

  bool m_stop = false;
  bool m_state_action = false;
  void (*m_state_hook)(void *) = nullptr;
  void *m_state_hook_context = nullptr;
  const char *m_note = nullptr;
  std::string m_miss_line;  // set when Run() stops at code that isn't recompiled
  u64 m_fields = 0;
  bool m_pace_started = false;
  std::chrono::steady_clock::time_point m_pace_time;
  u64 m_pace_cycles = 0;
  mutable std::mutex m_pace_mutex;
public:
  // GP7_PROFILE=1: every 5 s, where the guest thread's real time went.
  struct Profile {
    bool on = false;
    double idle_wait = 0, xfb_wait = 0, pace_sleep = 0;  // seconds
    double hle = 0, events = 0, icache = 0, overlay_find = 0, verify = 0, mmio = 0;  // seconds
    u64 fields = 0, slow_fields = 0;                     // slow: over 20 ms real
    u64 vi_fields = 0;                                   // fields the VI put out
    u64 disc_reads = 0, disc_bytes = 0;                  // DVDLowRead calls
    double worst_field = 0;
    // Idle-hook GPU waits, and those after which the GPU had posted an interrupt (PE
    // finish/token, CP): there the guest was waiting for the GPU's output.
    u64 idle_waits = 0, idle_waits_irq = 0;
    double idle_wait_irq = 0;  // seconds
    std::chrono::steady_clock::time_point start, last_field;
  };
  // The same, for the time since the last counted field: a field that took longer
  // than GP7_PROFILE_SLOW_MS (default 30) gets a line of its own.
  struct FieldProfile {
    double idle_wait = 0, xfb_wait = 0, pace_sleep = 0, hle = 0, events = 0, icache = 0,
           overlay_find = 0, verify = 0, mmio = 0;
    double worst_hle = 0, worst_event = 0;
    u32 worst_hle_address = 0;
    const void *worst_event_callback = nullptr;
    u64 vi_fields = 0, cycles = 0;  // cycles: the guest clock at the field before
  };
  Profile &Prof() { return m_profile; }
  FieldProfile &FieldProf() { return m_field_profile; }
  // Counts the VI's output fields for GP7_PROFILE (devices.cpp).
  void CountViField() {
    if (m_profile.on) {
      ++m_profile.vi_fields;
      ++m_field_profile.vi_fields;
    }
  }
  // For GP7_PROFILE: the renderer's counts of VI swaps, of frames it presented
  // (a swap of the frame already shown isn't presented again) and of shaders made.
  struct VideoCounts {
    std::uint64_t swaps = 0, presented = 0, shaders = 0;
  };
  void SetVideoCounter(VideoCounts (*counter)()) { m_video_counter = counter; }
private:
  void AddProfileTime(double Profile::*total, double FieldProfile::*field, double seconds) {
    m_profile.*total += seconds;
    m_field_profile.*field += seconds;
  }
  static int TimedHle(CPUState *cpu, u32 address);
  void AttachHooksToLibrary(const Common::DynamicLibrary &library, const char *what);
  void RunIdleHook();
  int (*m_hle_hook)(CPUState *, u32) = nullptr;
  VideoCounts (*m_video_counter)() = nullptr;
  double m_on_field_seconds = 0;
  std::unordered_map<u32, u32> m_window_pc_samples;  // GP7_PROFILE: over its 5 s window
  u64 m_window_poll_skips = 0, m_window_poll_cycles = 0;
  u64 m_window_dispatches = 0, m_window_cycles = 0;  // at the window's start  // OnField's own time (it runs inside a VI register write)
  VideoCounts m_last_video_counts;
  FieldProfile m_field_profile;
  Profile m_profile;  // the pacing base, read by the GPU thread
  void (*m_field_hook)(void *, u64) = nullptr;
  void *m_field_hook_context = nullptr;
  void (*m_idle_hook)(void *) = nullptr;
  void *m_idle_hook_context = nullptr;
  std::atomic<bool> m_pacing{false};
  u64 m_last_field_cycles = 0;
  bool m_reported_stuck = false;
  // Every 256th dispatch's pc, the last kPcSamples of the field (the watchdog report counts them).
  static constexpr u32 kPcSamples = 4096;
  std::array<u32, kPcSamples> m_pc_ring{};
  u32 m_pc_sample_count = 0;
  u64 m_dispatches = 0, m_overlay_dispatches = 0, m_interrupts = 0, m_idle_skips = 0;
  u64 m_fallbacks = 0;
  std::unordered_map<u32, u32> m_unknown_instructions;
};

} // namespace gp7
