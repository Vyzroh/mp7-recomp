// Between the host-neutral handlers (audio_hle.cpp) and a host's adapter.
#pragma once

#include <memory>
#include <vector>

#include "audio_hle.hpp"
#include "audio_host.hpp"

namespace gp7audio {

// Keeps the host and adds the handlers of `mode`.
void Setup(std::unique_ptr<AudioHost> host, Mode mode, std::vector<mp7::host::Function> *functions);
// Connects to guest memory. Called by the handlers on first use.
void Attach();

} // namespace gp7audio
