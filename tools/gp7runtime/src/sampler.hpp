// GP7_SAMPLE=<file>: a CPU profile of the guest thread. A second thread stops
// the guest thread about every millisecond, reads where it is (host RIP, its
// caller, and the guest pc) and lets it go again. At the end the counts go to
// <file> by module, by function (DbgHelp: PDBs and exports) and by guest pc.
// Windows only; elsewhere it does nothing.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace gp7 {

class Sampler {
public:
  // Samples the calling thread. guest_pc is read without a lock (a sample may
  // be off by one dispatch).
  static std::unique_ptr<Sampler> StartForThisThread(const std::string &path,
                                                     const volatile std::uint32_t *guest_pc);
  virtual ~Sampler() = default;
};

} // namespace gp7
