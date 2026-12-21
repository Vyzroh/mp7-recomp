// The machine's side of graphics: what the gather pipe, the CP/PE registers and
// the VI scan-out go to. The null port (src/video_null.cpp) only knows enough
// to raise PE finish and token interrupts, so a headless run gets past
// GXDrawDone. The renderer (tools/gp7video, gp7video::VideoCore) goes behind
// the same port.
#pragma once

#include <memory>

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
};

std::unique_ptr<VideoPort> MakeNullVideo(Machine &machine);

} // namespace gp7
