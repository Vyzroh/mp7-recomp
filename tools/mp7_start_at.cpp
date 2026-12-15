// --start-at on the runner: the steps of mp7_start_at_core.cpp, driven at the
// end of each VI field, with port 1's buttons through the input override.
#include "mp7_start_at.hpp"
#include "mp7_start_at_core.hpp"

#include "Common/HookableEvent.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"
#include "InputCommon/ControllerInterface/Touch/InputOverrider.h"
#include "VideoCommon/VideoEvents.h"

#include <iostream>

namespace mp7 {

struct StartAt::Impl {
  explicit Impl(std::string target, int humans) : core(std::move(target), humans) {}
  StartAtCore core;
  std::function<void()> stop;
  Common::EventHook hook;

  void OnField() {
    using ciface::Touch::ControlID;
    const auto press = [](StartAtCore::Button button, bool down) {
      ciface::Touch::SetControlState(0,
                                     button == StartAtCore::Button::A ?
                                         ControlID::GCPAD_A_BUTTON :
                                         ControlID::GCPAD_START_BUTTON,
                                     down ? 1.0 : 0.0);
    };
    const auto say = [](const std::string &line) { std::cout << line << std::endl; };
    if (!core.OnField(Core::System::GetInstance().GetMemory().GetRAM(), press, say))
      stop();
  }
};

StartAt::StartAt(std::string target, int humans)
    : m_impl(std::make_unique<Impl>(std::move(target), humans)) {}
StartAt::~StartAt() = default;

void StartAt::Attach(std::function<void()> stop) {
  m_impl->stop = std::move(stop);
  // This can stay, because an override ends when the real button changes.
  ciface::Touch::RegisterGameCubeInputOverrider(0);
  Impl *impl = m_impl.get();
  m_impl->hook = Core::System::GetInstance().GetVideoEvents().vi_end_field_event.Register(
      [impl] { impl->OnField(); });
}

bool StartAt::Finish() {
  m_impl->hook = {};
  return m_impl->core.Reached();
}

} // namespace mp7
