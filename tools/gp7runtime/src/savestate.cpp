#include "savestate.hpp"

#include "audio_hle.hpp"
#include "mp7_hle.hpp"
#include "save_paths.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gp7 {

SaveStateManager::SaveStateManager(Config config) : m_cfg(std::move(config)) {}

savestate::Header SaveStateManager::MakeExpectedHeader() const {
  savestate::Header h{};
  h.format_version = savestate::kFormatVersion;
  h.platform_tag = savestate::CurrentPlatformTag();
  h.region_id = m_cfg.region_id;
  h.revision = m_cfg.revision;
  h.widescreen_16_9 = m_cfg.widescreen_16_9;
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

void SaveStateManager::Notify(const std::string &message) {
  std::fprintf(stderr, "[savestate] %s\n", message.c_str());
  if (m_cfg.show_osd)
    m_cfg.show_osd(message);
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
    if (SaveToFile(req.path, &error)) {
      Notify("Saved state (" + req.label + ")");
    } else {
      m_last_failed = true;
      m_last_error = error;
      Notify("Save failed (" + req.label + "): " + error);
    }
  } else {
    if (LoadFromFile(req.path, &error)) {
      Notify("Loaded state (" + req.label + ")");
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
  std::vector<savestate::Section> sections;
  sections.push_back({savestate::kSecCore, std::move(core_buf.Data())});
  sections.push_back({savestate::kSecRam, std::move(ram_buf)});
  sections.push_back({savestate::kSecDevices, std::move(dev_buf.Data())});
  sections.push_back({savestate::kSecAram, std::move(aram_buf)});
  sections.push_back({savestate::kSecAudio, std::move(audio_buf)});
  sections.push_back({savestate::kSecHle, std::move(hle_buf.Data())});
  sections.push_back({savestate::kSecVideo, std::move(video_buf)});

  std::vector<u8> encoded;
  if (!savestate::EncodeFile(MakeExpectedHeader(), sections, encoded, error))
    return false;
  return savestate::WriteFileAtomic(path, encoded.data(), encoded.size(), error);
}

bool SaveStateManager::LoadFromFile(const std::filesystem::path &path, std::string *error) {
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

  // ---- PHASE 1: Read and validate EVERYTHING before mutating any live state ----
  std::vector<u8> raw;
  if (!savestate::ReadFileBytes(path, raw, error))
    return false;

  savestate::ParsedFile parsed;
  if (!savestate::DecodeFile(std::move(raw), parsed, error))
    return false;
  if (!savestate::CheckCompatibility(parsed.header, MakeExpectedHeader(), error))
    return false;

  const auto *sec_core = parsed.Find(savestate::kSecCore);
  const auto *sec_ram = parsed.Find(savestate::kSecRam);
  const auto *sec_dev = parsed.Find(savestate::kSecDevices);
  const auto *sec_aram = parsed.Find(savestate::kSecAram);
  const auto *sec_audio = parsed.Find(savestate::kSecAudio);
  const auto *sec_hle = parsed.Find(savestate::kSecHle);
  const auto *sec_video = parsed.Find(savestate::kSecVideo);
  if (!sec_core || !sec_ram || !sec_dev || !sec_aram || !sec_audio || !sec_hle || !sec_video) {
    if (error)
      *error = "save state is missing one or more required sections";
    return false;
  }
  if (sec_ram->size != m_cfg.core->RamSize()) {
    if (error)
      *error = "save state RAM size does not match";
    return false;
  }
  if (sec_aram->size != DspAramSize(*m_cfg.devices)) {
    if (error)
      *error = "save state ARAM size does not match";
    return false;
  }

  if (!m_cfg.core->ValidateState(sec_core->data, sec_core->size, error))
    return false;
  if (!ValidateDevicesState(sec_dev->data, sec_dev->size, error))
    return false;
  if (!gp7audio::ValidateState(sec_audio->data, sec_audio->size, error))
    return false;

  // Validate HLE sub-slices (disc, pad, SRAM).
  StateReader hle_r(sec_hle->data, sec_hle->size);
  u32 disc_len = 0, pad_len = 0;
  if (!hle_r.ReadU32(disc_len)) {
    if (error)
      *error = "corrupt HLE section (disc length)";
    return false;
  }
  const u8 *disc_ptr = hle_r.Slice(disc_len);
  if (!disc_ptr || !mp7::hle::ValidateDiscState(disc_ptr, disc_len, error))
    return false;
  if (!hle_r.ReadU32(pad_len)) {
    if (error)
      *error = "corrupt HLE section (pad length)";
    return false;
  }
  const u8 *pad_ptr = hle_r.Slice(pad_len);
  if (!pad_ptr || !mp7::hle::ValidatePadState(pad_ptr, pad_len, error))
    return false;
  std::array<u8, 64> sram{};
  if (!hle_r.ReadBytes(sram.data(), sram.size()) || !hle_r.AtEnd()) {
    if (error)
      *error = "corrupt HLE section (SRAM)";
    return false;
  }

  if (!m_cfg.video->ValidateState(sec_video->data, sec_video->size, error))
    return false;

  // ---- PHASE 2: Everything validated. Flush GPU and apply state ----
  // Shouldn't fail any more. If it does, the machine is half replaced: stop instead of playing on
  // (and saving to the memory card) in a broken state.
  const auto broken = [this] {
    m_cfg.core->RequestStop();
    return false;
  };
  m_cfg.video->FlushGpu();

  // Restore RAM & ARAM first so VideoCommon/HLE see restored guest memory.
  std::memcpy(m_cfg.core->Ram(), sec_ram->data, sec_ram->size);
  std::memcpy(DspAram(*m_cfg.devices), sec_aram->data, sec_aram->size);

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
