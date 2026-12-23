#include "savestate.hpp"

#include "audio_hle.hpp"
#include "mp7_hle.hpp"
#include "save_paths.hpp"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gp7 {

SaveStateManager::SaveStateManager(Config config)
    : m_cfg(std::move(config)),
      m_widescreen_16_9(m_cfg.widescreen_16_9),
      m_current_aspect(m_cfg.initial_aspect) {}

savestate::Header SaveStateManager::MakeExpectedHeader() const {
  savestate::Header h{};
  h.format_version = savestate::kFormatVersion;
  h.platform_tag = savestate::CurrentPlatformTag();
  h.region_id = m_cfg.region_id;
  h.revision = m_cfg.revision;
  h.widescreen_16_9 = m_widescreen_16_9;
  h.video_kind = m_cfg.video ? m_cfg.video->StateVideoKind() : 0;
  h.audio_native = gp7audio::IsNativeActive();
  if (const StaticRecompModuleDesc *desc = m_cfg.core ? m_cfg.core->Module() : nullptr) {
    h.module_num_chunks = desc->num_chunk_ranges;
    h.module_chunk_hash = savestate::HashBytes(
        reinterpret_cast<const std::uint8_t *>(desc->chunk_hashes),
        desc->num_chunk_ranges * sizeof(std::uint64_t));
  }
  h.overlay_stamp = m_cfg.overlay_stamp;
  h.video_state_abi = m_cfg.video ? m_cfg.video->StateAbiTag() : 0;
  return h;
}

savestate::Meta SaveStateManager::MakeCurrentMeta() const {
  savestate::Meta m{};
  m.app_version = m_cfg.app_version;
  m.picture_format = m_widescreen_16_9 ? "16:9" : "4:3";
  m.internal_resolution = m_cfg.internal_resolution;
  m.antialiasing = m_cfg.antialiasing;
  m.renderer = m_cfg.renderer;
  m.ver_core = savestate::kSecCoreVersion;
  m.ver_ram = savestate::kSecRamVersion;
  m.ver_devices = savestate::kSecDevicesVersion;
  m.ver_aram = savestate::kSecAramVersion;
  m.ver_audio = savestate::kSecAudioVersion;
  m.ver_hle = savestate::kSecHleVersion;
  m.ver_video = savestate::kSecVideoVersion;
  return m;
}

void SaveStateManager::Notify(const std::string &message, int duration_ms) {
  std::fprintf(stderr, "[savestate] %s\n", message.c_str());
  if (m_cfg.show_osd)
    m_cfg.show_osd(message, duration_ms);
  if (m_cfg.host)
    m_cfg.host->ShowStatusMessage(message);
}

void SaveStateManager::QueueSaveSlot(int slot) {
  if (m_cfg.netplay) {
    Notify("Save states are disabled in netplay");
    return;
  }
  if (m_cfg.state_dir.empty()) {
    Notify("Cannot save state: no user folder configured");
    return;
  }
  const std::filesystem::path path = savestate::SlotPath(m_cfg.state_dir, m_cfg.region_id, slot);
  m_pending = {true, true, false, slot, path, "slot " + std::to_string(slot)};
  if (m_cfg.core)
    m_cfg.core->RequestStateAction();
}

void SaveStateManager::QueueLoadSlot(int slot) {
  if (m_cfg.netplay) {
    Notify("Save states are disabled in netplay");
    return;
  }
  if (m_cfg.state_dir.empty()) {
    Notify("Cannot load state: no user folder configured");
    return;
  }
  const std::filesystem::path path = savestate::SlotPath(m_cfg.state_dir, m_cfg.region_id, slot);
  m_pending = {true, false, false, slot, path, "slot " + std::to_string(slot)};
  if (m_cfg.core)
    m_cfg.core->RequestStateAction();
}

void SaveStateManager::QueueSaveFile(const std::filesystem::path &path, const std::string &label) {
  if (m_cfg.netplay) {
    Notify("Save states are disabled in netplay");
    return;
  }
  m_pending = {true, true, false, 0, path, label.empty() ? PathToUtf8(path.filename()) : label};
  if (m_cfg.core)
    m_cfg.core->RequestStateAction();
}

void SaveStateManager::QueueLoadFile(const std::filesystem::path &path, const std::string &label,
                                     bool stop_on_fail) {
  if (m_cfg.netplay) {
    Notify("Save states are disabled in netplay");
    if (stop_on_fail && m_cfg.core)
      m_cfg.core->RequestStop();
    return;
  }
  m_pending = {true, false, stop_on_fail, 0, path,
               label.empty() ? PathToUtf8(path.filename()) : label};
  if (m_cfg.core)
    m_cfg.core->RequestStateAction();
}

void SaveStateManager::RunPending() {
  if (!m_pending.active)
    return;
  const Pending req = m_pending;
  m_pending = {};
  m_last_failed = false;
  m_last_error.clear();

  std::string error;
  if (req.save) {
    m_confirm.Cancel();
    if (SaveToFile(req.path, &error)) {
      Notify("Saved state (" + req.label + ")");
    } else {
      m_last_failed = true;
      m_last_error = error;
      Notify("Save failed (" + req.label + "): " + error);
    }
  } else {
    bool awaiting_confirm = false;
    std::string switched_note;
    if (LoadFromFileImpl(req.path, req.slot, req.label, &error, &awaiting_confirm, &switched_note)) {
      if (!awaiting_confirm) {
        if (!switched_note.empty())
          Notify("Loaded state (" + req.label + ") - " + switched_note, 4500);
        else
          Notify("Loaded state (" + req.label + ")");
      }
    } else {
      m_last_failed = true;
      m_last_error = error;
      Notify("Load refused (" + req.label + "): " + error);
      if (req.stop_on_fail && m_cfg.core)
        m_cfg.core->RequestStop();
    }
  }
}

bool SaveStateManager::SaveToFile(const std::filesystem::path &path, std::string *error) {
  if (m_cfg.netplay) {
    if (error)
      *error = "save states are disabled in netplay";
    return false;
  }
  if (!m_cfg.core || !m_cfg.devices || !m_cfg.video || !m_cfg.host) {
    if (error)
      *error = "runtime is not ready for save states";
    return false;
  }

  // 1. Flush GPU thread so all FIFO commands are processed and GPU events are posted.
  m_cfg.video->FlushGpu();

  // 2. Capture Core (publishes timebase, drains posted events, verifies all event IDs).
  StateWriter core_buf;
  if (!m_cfg.core->SaveState(core_buf, error))
    return false;

  // 3. Capture RAM (24 MB).
  std::vector<u8> ram_buf(m_cfg.core->Ram(), m_cfg.core->Ram() + m_cfg.core->RamSize());

  // 4. Capture Devices + ARAM (16 MB).
  StateWriter dev_buf;
  SaveDevicesState(*m_cfg.devices, dev_buf);
  const u32 aram_size = DspAramSize(*m_cfg.devices);
  std::vector<u8> aram_buf(DspAram(*m_cfg.devices), DspAram(*m_cfg.devices) + aram_size);

  // 5. Capture Audio.
  std::vector<u8> audio_buf;
  if (!gp7audio::SaveState(audio_buf, error))
    return false;

  // 6. Capture HLE (disc — waits for any in-flight host disk read — pad, SRAM).
  StateWriter hle_buf;
  std::vector<u8> disc_buf, pad_buf;
  mp7::hle::SaveDiscState(disc_buf);
  mp7::hle::SavePadState(pad_buf);
  hle_buf.WriteU32(static_cast<u32>(disc_buf.size()));
  hle_buf.WriteBytes(disc_buf.data(), disc_buf.size());
  hle_buf.WriteU32(static_cast<u32>(pad_buf.size()));
  hle_buf.WriteBytes(pad_buf.data(), pad_buf.size());
  const auto &sram = m_cfg.host->Sram();
  hle_buf.WriteBytes(sram.data(), sram.size());

  // 7. Capture Video (GPFifo + PI FIFO + VideoCommon_DoState).
  std::vector<u8> video_buf;
  if (!m_cfg.video->SaveState(video_buf, error))
    return false;

  // 8. Encode container and write atomically (tmp + flush/fsync + rename).
  m_confirm.Cancel();
  std::vector<savestate::Section> sections;
  sections.push_back({savestate::kSecCore, std::move(core_buf.Data())});
  sections.push_back({savestate::kSecRam, std::move(ram_buf)});
  sections.push_back({savestate::kSecDevices, std::move(dev_buf.Data())});
  sections.push_back({savestate::kSecAram, std::move(aram_buf)});
  sections.push_back({savestate::kSecAudio, std::move(audio_buf)});
  sections.push_back({savestate::kSecHle, std::move(hle_buf.Data())});
  sections.push_back({savestate::kSecVideo, std::move(video_buf)});
  sections.push_back({savestate::kSecMeta, savestate::EncodeMeta(MakeCurrentMeta())});

  std::vector<u8> encoded;
  if (!savestate::EncodeFile(MakeExpectedHeader(), sections, encoded, error))
    return false;
  return savestate::WriteFileAtomic(path, encoded.data(), encoded.size(), error);
}

bool SaveStateManager::LoadFromFile(const std::filesystem::path &path, std::string *error) {
  bool awaiting_confirm = false;
  std::string switched_note;
  return LoadFromFileImpl(path, 0, PathToUtf8(path.filename()), error, &awaiting_confirm,
                          &switched_note);
}

bool SaveStateManager::LoadFromFileImpl(const std::filesystem::path &path, int slot,
                                        const std::string &label, std::string *error,
                                        bool *awaiting_confirm,
                                        std::string *switched_format_note) {
  if (awaiting_confirm)
    *awaiting_confirm = false;
  if (switched_format_note)
    switched_format_note->clear();
  if (m_cfg.netplay) {
    m_confirm.Cancel();
    if (error)
      *error = "save states are disabled in netplay";
    return false;
  }
  if (!m_cfg.core || !m_cfg.devices || !m_cfg.video || !m_cfg.host) {
    m_confirm.Cancel();
    if (error)
      *error = "runtime is not ready for save states";
    return false;
  }

  // ---- PHASE 1: Read and validate EVERYTHING before mutating any live state ----
  std::uint64_t file_size = 0;
  std::int64_t file_mtime_ns = 0;
  savestate::FileFingerprint(path, file_size, file_mtime_ns);

  std::vector<u8> raw;
  if (!savestate::ReadFileBytes(path, raw, error)) {
    m_confirm.Cancel();
    return false;
  }

  savestate::ParsedFile parsed;
  if (!savestate::DecodeFile(std::move(raw), parsed, error)) {
    m_confirm.Cancel();
    return false;
  }

  bool has_meta = false;
  savestate::Meta meta{};
  if (const auto *sec_meta = parsed.Find(savestate::kSecMeta)) {
    if (!savestate::DecodeMeta(sec_meta->data, sec_meta->size, meta, error) ||
        !savestate::CheckSectionVersions(meta, error)) {
      m_confirm.Cancel();
      return false;
    }
    has_meta = true;
  }

  const savestate::Header expected = MakeExpectedHeader();
  bool build_differs = false;
  if (!savestate::CheckCompatibility(parsed.header, expected, error, &build_differs)) {
    m_confirm.Cancel();
    return false;
  }

  const bool target_widescreen = parsed.header.widescreen_16_9;
  if (target_widescreen && !m_widescreen_16_9 && !m_cfg.core->HasPatchSet("16:9 Widescreen")) {
    m_confirm.Cancel();
    if (error)
      *error = "cannot switch to 16:9: overlay library has no 16:9 Widescreen patch set";
    return false;
  }

  const auto *sec_core = parsed.Find(savestate::kSecCore);
  const auto *sec_ram = parsed.Find(savestate::kSecRam);
  const auto *sec_dev = parsed.Find(savestate::kSecDevices);
  const auto *sec_aram = parsed.Find(savestate::kSecAram);
  const auto *sec_audio = parsed.Find(savestate::kSecAudio);
  const auto *sec_hle = parsed.Find(savestate::kSecHle);
  const auto *sec_video = parsed.Find(savestate::kSecVideo);
  if (!sec_core || !sec_ram || !sec_dev || !sec_aram || !sec_audio || !sec_hle || !sec_video) {
    m_confirm.Cancel();
    if (error)
      *error = "save state is missing one or more required sections";
    return false;
  }
  if (sec_ram->size != m_cfg.core->RamSize()) {
    m_confirm.Cancel();
    if (error)
      *error = "save state RAM size does not match";
    return false;
  }
  if (sec_aram->size != DspAramSize(*m_cfg.devices)) {
    m_confirm.Cancel();
    if (error)
      *error = "save state ARAM size does not match";
    return false;
  }

  if (!m_cfg.core->ValidateState(sec_core->data, sec_core->size, error) ||
      !ValidateDevicesState(sec_dev->data, sec_dev->size, error) ||
      !gp7audio::ValidateState(sec_audio->data, sec_audio->size, error)) {
    m_confirm.Cancel();
    return false;
  }

  // Validate HLE sub-slices (disc, pad, SRAM).
  StateReader hle_r(sec_hle->data, sec_hle->size);
  u32 disc_len = 0, pad_len = 0;
  if (!hle_r.ReadU32(disc_len)) {
    m_confirm.Cancel();
    if (error)
      *error = "corrupt HLE section (disc length)";
    return false;
  }
  const u8 *disc_ptr = hle_r.Slice(disc_len);
  if (!disc_ptr || !mp7::hle::ValidateDiscState(disc_ptr, disc_len, error)) {
    m_confirm.Cancel();
    return false;
  }
  if (!hle_r.ReadU32(pad_len)) {
    m_confirm.Cancel();
    if (error)
      *error = "corrupt HLE section (pad length)";
    return false;
  }
  const u8 *pad_ptr = hle_r.Slice(pad_len);
  if (!pad_ptr || !mp7::hle::ValidatePadState(pad_ptr, pad_len, error)) {
    m_confirm.Cancel();
    return false;
  }
  std::array<u8, 64> sram{};
  if (!hle_r.ReadBytes(sram.data(), sram.size()) || !hle_r.AtEnd()) {
    m_confirm.Cancel();
    if (error)
      *error = "corrupt HLE section (SRAM)";
    return false;
  }

  if (!m_cfg.video->ValidateState(sec_video->data, sec_video->size, error)) {
    m_confirm.Cancel();
    return false;
  }

  // Settings differences: warn on first press for interactive slots; CLI loads immediately.
  const savestate::SettingsDiff diff =
      savestate::CompareSettings(parsed.header, has_meta ? &meta : nullptr, expected,
                                 MakeCurrentMeta());
  if (diff.Any()) {
    const std::string warning = savestate::FormatSettingsWarning(diff, slot, label);
    if (slot > 0) {
      const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
      if (!m_confirm.CheckOrArm(slot, path, file_size, file_mtime_ns, now_ms)) {
        Notify(warning, 6000);
        if (awaiting_confirm)
          *awaiting_confirm = true;
        return true;
      }
    } else {
      m_confirm.Cancel();
      Notify(warning, 4000);
    }
  } else {
    m_confirm.Cancel();
  }

  if (build_differs) {
    std::fprintf(stderr,
                 "[savestate] build differs (module/overlays changed); continuing with RAM code "
                 "verification\n");
  }

  // ---- PHASE 2: Everything validated. Flush GPU and apply state ----
  // Shouldn't fail any more. If it does, the machine is half replaced: stop instead of playing on
  // (and saving to the memory card) in a broken state.
  const auto broken = [this] {
    m_cfg.core->RequestStop();
    return false;
  };
  m_cfg.video->FlushGpu();

  // Restore RAM & ARAM first so VideoCommon/HLE/Overlays see restored guest memory.
  std::memcpy(m_cfg.core->Ram(), sec_ram->data, sec_ram->size);
  std::memcpy(DspAram(*m_cfg.devices), sec_aram->data, sec_aram->size);

  // Switch 4:3 <-> 16:9 for this session only (config.ini unchanged).
  if (target_widescreen != m_widescreen_16_9) {
    if (!m_cfg.core->SetPatchSet(target_widescreen ? "16:9 Widescreen" : "")) {
      if (error)
        *error = "failed to switch picture format patch set";
      return broken();
    }
    const std::string target_aspect =
        (target_widescreen == m_cfg.widescreen_16_9)
            ? m_cfg.initial_aspect
            : (target_widescreen ? std::string("16:9") : std::string("4:3"));
    m_cfg.video->SetAspectRatio(target_aspect);
    m_widescreen_16_9 = target_widescreen;
    m_current_aspect = target_aspect;
    if (switched_format_note) {
      *switched_format_note = target_widescreen ? "switched to 16:9 for this session"
                                                : "switched to 4:3 for this session";
    }
  }

  if (!m_cfg.core->LoadState(sec_core->data, sec_core->size, error))
    return broken();
  if (!LoadDevicesState(*m_cfg.devices, sec_dev->data, sec_dev->size, error))
    return broken();
  if (!gp7audio::LoadState(sec_audio->data, sec_audio->size, error))
    return broken();
  if (!mp7::hle::LoadDiscState(*m_cfg.host, disc_ptr, disc_len, error))
    return broken();
  if (!mp7::hle::LoadPadState(*m_cfg.host, pad_ptr, pad_len, error))
    return broken();
  m_cfg.host->RestoreSram(sram);
  mp7::hle::MicOnStateLoad(*m_cfg.host);
  mp7::hle::CardOnStateLoad(*m_cfg.host, &m_cfg.core->Cpu());
  m_cfg.host->OnStateLoaded();

  if (!m_cfg.video->LoadState(sec_video->data, sec_video->size, error))
    return broken();

  // Mark casual achievements ("savestate"), as v0.3.6 did.
  m_cfg.host->MarkCasual("savestate");
  return true;
}

} // namespace gp7
