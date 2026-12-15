// Deterministic input replay used as a regression baseline (diagnostic, opt-in).
//
// A script drives the controllers by emulated video field instead of wall-clock
// time, and guest memory is hashed at fixed fields. Two builds that behave the
// same produce the same checkpoints.csv.
#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace mp7 {

class Replay {
public:
  // Returns null and fills `error` if the script can't be used.
  static std::unique_ptr<Replay> Load(const std::filesystem::path &script,
                                      const std::filesystem::path &output,
                                      std::string *error);
  ~Replay();

  // Call after Runtime::Create and before Run. `stop` is called from the CPU
  // thread when the script ends.
  void Attach(std::function<void()> stop);
  // Call after Run returns. False if the game stopped before the script ended.
  bool Finish();

private:
  struct Impl;
  explicit Replay(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> m_impl;
};

} // namespace mp7
