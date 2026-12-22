// SPDX-License-Identifier: Apache-2.0

#ifndef SYSTEM_PULSE_GPU_MONITOR_H
#define SYSTEM_PULSE_GPU_MONITOR_H

#include "system-stats.h"

#include <memory>

namespace Pulse
{
struct GpuSample
{
  std::string name;
  std::string activity{"GPU utilization"};
  std::optional<float> usage;
  std::optional<float> temperature;
  Capacity memory;
};

class GpuMonitor
{
public:
  GpuMonitor();
  ~GpuMonitor();

  void SetActive(bool active);
  std::optional<GpuSample> TakeSample();

private:
  struct Impl;
  std::unique_ptr<Impl> mImpl;
};
} // namespace Pulse

#endif
