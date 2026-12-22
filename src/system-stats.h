// SPDX-License-Identifier: Apache-2.0

#ifndef SYSTEM_PULSE_SYSTEM_STATS_H
#define SYSTEM_PULSE_SYSTEM_STATS_H

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Pulse
{
struct Capacity
{
  uint64_t total{0};
  uint64_t used{0};
};

struct Volume
{
  std::string mount;
  std::string device;
  std::string filesystem;
  Capacity space;
  uint64_t available{0};

  Capacity UsableSpace() const
  {
    return {space.used + available, space.used};
  }
};

struct StorageSample
{
  Capacity systemVolume;
  std::optional<std::vector<Volume>> volumes;
};

struct Machine
{
  std::string hostname;
  std::string os;
  std::string kernel;
  std::string processor;
  long threads{0};
};

struct Sample
{
  struct Core
  {
    unsigned id;
    std::optional<float> usage;
  };

  std::optional<float> cpu;
  std::vector<Core> cores;
  std::optional<float> temperature;
  std::optional<std::array<double, 3>> load;
  Capacity memory;
  Capacity swap;
  std::optional<uint64_t> uptime;
};

class SystemStats
{
public:
  SystemStats();
  const Machine& GetMachine() const;
  Sample Read(bool detailed);
  void ResetRates();
  static StorageSample ReadStorage(bool detailed);

private:
  using Clock = std::chrono::steady_clock;
  struct CpuTimes
  {
    uint64_t total{0};
    uint64_t idle{0};
  };
  struct CoreTimes
  {
    unsigned id;
    CpuTimes times;
  };

  void ReadCpu(Sample& sample);
  static std::optional<float> CpuUsage(CpuTimes previous, CpuTimes current);

  Machine mMachine;
  std::vector<std::filesystem::path> mTemperatureInputs;
  std::optional<CpuTimes> mPreviousCpu;
  std::vector<CoreTimes> mPreviousCores, mCurrentCores;
  Clock::time_point mNextAuxiliarySample{};
  std::optional<float> mTemperature;
};
} // namespace Pulse

#endif
