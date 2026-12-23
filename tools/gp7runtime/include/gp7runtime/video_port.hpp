// The machine's side of graphics: what the gather pipe, the CP/PE registers and
// the VI scan-out go to. The null port (src/video_null.cpp) only knows enough
// to raise PE finish and token interrupts, so a headless run gets past
// GXDrawDone. The renderer (tools/gp7video, gp7video::VideoCore) goes behind
// the same port.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "gp7runtime/machine.hpp"

namespace gp7 {

class VideoPort {
public:
  virtual ~VideoPort() = default;
  // A store to the write-gather pipe page (0xCC008000); value in its low bytes.
  virtual void PipeWrite(u64 value, u32 size) = 0;
  // WPAR bit 0.
  virtual bool PipeHasData() = 0;
  virtual void PipeReset() = 0;
  // The pipe's buffer for the guest's inline stores, or {} if stores must go through PipeWrite.
  // `burst` must do what PipeWrite does after it appends: hand out whole 32-byte bursts.
  struct GatherPipeFast {
    u8 *base = nullptr;
    size_t *count = nullptr;
    void (*burst)() = nullptr;
  };
  virtual GatherPipeFast GatherPipe() { return {}; }
  // CP (0x0C000000), PE (0x0C001000) and the PI FIFO registers 0x0C00300C-0x0C00301B.
  virtual u64 Read(u32 physical, u32 size) = 0;
  virtual void Write(u32 physical, u64 value, u32 size) = 0;
  // A VI field shows the frame buffer at `xfb` (guest address).
  virtual void OutputXfb(u32 xfb, u32 width, u32 stride, u32 height) = 0;
  virtual void EndOfField() = 0;

  // Save-state hooks.
  // FlushGpu waits until any GPU thread has caught up and posted its events.
  virtual void FlushGpu() {}
  // Switches output aspect ("auto", "4:3", "16:9", "stretch") for this session.
  virtual void SetAspectRatio(const std::string &aspect) { (void)aspect; }
  // 0 = video_null stand-in, 1 = gp7video Null backend, 2 = gp7video GPU backend.
  virtual u8 StateVideoKind() const { return 0; }
  // ABI tag for VideoCommon_DoState (0 for video_null).
  virtual u32 StateAbiTag() const { return 0; }
  virtual bool SaveState(std::vector<u8> &out, std::string *error) {
    (void)out;
    if (error)
      *error = "video backend does not support save states";
    return false;
  }
  virtual bool ValidateState(const u8 *data, std::size_t size, std::string *error) const {
    (void)data;
    (void)size;
    if (error)
      *error = "video backend does not support save states";
    return false;
  }
  virtual bool LoadState(const u8 *data, std::size_t size, std::string *error) {
    (void)data;
    (void)size;
    if (error)
      *error = "video backend does not support save states";
    return false;
  }
};

std::unique_ptr<VideoPort> MakeNullVideo(Machine &machine);

} // namespace gp7
