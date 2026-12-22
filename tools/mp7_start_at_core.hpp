// The steps of --start-at without any host: guest data and two buttons of port 1.
// mp7_start_at.cpp drives it on the runner; the native host drives it from its
// VI fields (tools/gp7runtime).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace mp7 {

class StartAtCore {
public:
  enum class Button { A, Start };
  using Press = std::function<void(Button button, bool down)>;
  // Lines for the log ("start-at: m701dll" and the errors).
  using Say = std::function<void(const std::string &line)>;

  // `target` is an overlay name such as "m701" or "w01", or "menu" to stay in
  // the overlay menu. The first `humans` players are people.
  StartAtCore(std::string target, int humans);
  ~StartAtCore();

  // Once per VI field with guest RAM (MEM1, big-endian). False when the run
  // should stop because the target can't be started.
  bool OnField(std::uint8_t *ram, const Press &press, const Say &say);
  // True once the target overlay runs (or the menu is up, for "menu").
  bool Reached() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace mp7
