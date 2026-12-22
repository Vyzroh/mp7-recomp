// Which parts of the console library are replaced. Apart from mp7_hle.hpp because
// the runtime's own module header can't be included together with that one.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mp7::hle {

struct Options {
  bool restart = false;  // B + X + Start without the disc's loader
  bool disc = false;     // files straight from the game folder
  bool card = false;     // saves straight from the GCI folder
  bool pad = false;      // controllers straight from the input library
  bool mic = false;      // microphone straight from the host
  bool time = false;     // the settings memory on the clock chip
  std::filesystem::path game_root;
  std::filesystem::path user_directory;
  // Parts that live outside tools/ (mp7::host::RegisterPart), in the order given.
  std::vector<std::string> extra;
};

// Names of the parts that something outside tools/ registered. Kept here, apart
// from their functions, so that the runner can check names without the module
// headers.
inline std::vector<std::string> &ExtraPartNames() {
  static std::vector<std::string> names;
  return names;
}

inline Options &MutableOptions() {
  static Options options;
  return options;
}

// Valid after Install. Handlers run on the CPU thread.
inline const Options &GetOptions() { return MutableOptions(); }

// Adds the comma-separated subsystems in `list` ("disc,card", "all"). "all" means
// the parts in Options; a registered extra part has to be named. False, with the
// reason, if a name is unknown.
inline bool ParseSubsystems(std::string_view list, Options *options, std::string *error) {
  const struct {
    std::string_view name;
    bool Options::*member;
  } names[] = {{"restart", &Options::restart}, {"disc", &Options::disc}, {"card", &Options::card},
               {"pad", &Options::pad},         {"mic", &Options::mic},   {"time", &Options::time}};
  while (!list.empty()) {
    const std::size_t comma = list.find(',');
    const std::string_view name = list.substr(0, comma);
    list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
    bool known = name.empty();
    for (const auto &entry : names) {
      if (name == entry.name || name == "all") {
        options->*entry.member = true;
        known = true;
      }
    }
    for (const std::string &extra : ExtraPartNames()) {
      if (name == extra) {
        options->extra.emplace_back(name);
        known = true;
      }
    }
    if (!known) {
      *error = "unknown part '" + std::string(name) +
               "'; use restart, disc, card, pad, mic, time or all";
      return false;
    }
  }
  return true;
}

// Call before Runtime::Create. Each host defines it: it keeps the options and
// installs the handlers of the parts that are on.
void Install(Options options);

} // namespace mp7::hle
