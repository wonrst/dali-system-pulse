// SPDX-License-Identifier: Apache-2.0

#ifndef SYSTEM_PULSE_DESKTOP_PANEL_H
#define SYSTEM_PULSE_DESKTOP_PANEL_H

#include "system-stats.h"

#include <functional>
#include <memory>
#include <optional>

namespace Pulse
{
inline constexpr char APP_ID[] = "com.local.SystemPulse";

class DesktopPanel
{
public:
  struct Actions
  {
    std::function<void()> show;
    std::function<void()> hide;
    std::function<void()> pause;
    std::function<void()> quit;
    std::function<void()> availabilityChanged;
  };

  DesktopPanel();
  ~DesktopPanel();

  bool ForwardToExisting();
  // True while waiting for the initial panel registration result.
  bool Start(uint32_t windowId, Actions actions);
  void Stop();
  bool Available() const;
  void Update(std::optional<float> cpu, std::optional<float> memory, std::optional<float> gpu, std::optional<float> disk,
              const std::vector<Sample::Core>& cores);
  void SetPaused(bool paused);

private:
  struct State;
  std::unique_ptr<State> mState;
};
} // namespace Pulse

#endif
