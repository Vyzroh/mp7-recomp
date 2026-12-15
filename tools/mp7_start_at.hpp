// Starts the game at a chosen minigame, board or menu (diagnostic, opt-in).
//
// The game still contains its developers' overlay menu, but nothing opens it.
// This puts that menu in the place of the file select screen, gives the players
// characters and lets the menu start the chosen overlay. Only guest data is
// changed, so all code still runs natively.
#pragma once

#include <functional>
#include <memory>
#include <string>

namespace mp7 {

class StartAt {
public:
  // `target` is an overlay name such as "m701" or "w01", or "menu" to stay in
  // the overlay menu. The first `humans` players are people, the others are
  // played by the game.
  StartAt(std::string target, int humans);
  ~StartAt();

  // Call after Runtime::Create and before Run. `stop` is called from the CPU
  // thread if the target doesn't exist.
  void Attach(std::function<void()> stop);
  // Call after Run returns. False if the target wasn't reached.
  bool Finish();

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace mp7
