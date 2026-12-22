// SPDX-License-Identifier: Apache-2.0

#include "system-stats.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mntent.h>
#include <sstream>
#include <string_view>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace Pulse
{
namespace
{
bool ReadCounter(std::string_view& fields, uint64_t& value)
{
  const auto start = fields.find_first_not_of(" \t");
  if(start == std::string_view::npos)
  {
    return false;
  }
  fields.remove_prefix(start);
  const auto parsed = std::from_chars(fields.data(), fields.data() + fields.size(), value);
  fields.remove_prefix(parsed.ptr - fields.data());
  return parsed.ec == std::errc{} && (fields.empty() || fields.front() == ' ' || fields.front() == '\t');
}

std::string FirstLine(const std::filesystem::path& path)
{
  std::ifstream input(path);
  std::string line;
  std::getline(input, line);
  return line;
}

std::string Trim(const std::string& text)
{
  const auto start = text.find_first_not_of(" \t\r\n");
  if(start == std::string::npos)
  {
    return {};
  }
  return text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
}

Machine ReadMachine()
{
  Machine result;
  utsname identity{};
  if(uname(&identity) == 0)
  {
    result.hostname = identity.nodename;
    result.kernel = identity.release;
  }
  result.threads = sysconf(_SC_NPROCESSORS_ONLN);

  std::ifstream os("/etc/os-release");
  std::string line;
  while(std::getline(os, line))
  {
    if(line.compare(0, 12, "PRETTY_NAME=") == 0)
    {
      std::istringstream value(line.substr(12));
      value >> std::quoted(result.os);
      break;
    }
  }

  std::ifstream cpu("/proc/cpuinfo");
  while(std::getline(cpu, line))
  {
    const auto colon = line.find(':');
    if(colon != std::string::npos && Trim(line.substr(0, colon)) == "model name")
    {
      result.processor = Trim(line.substr(colon + 1));
      break;
    }
  }
  return result;
}

std::vector<std::filesystem::path> FindTemperatureInputs()
{
  namespace fs = std::filesystem;
  std::vector<fs::path> inputs;
  std::error_code error;
  for(fs::directory_iterator hwmon("/sys/class/hwmon", error); !error && hwmon != fs::directory_iterator(); hwmon.increment(error))
  {
    const auto path = hwmon->path();
    const auto name = FirstLine(path / "name");
    if(name != "coretemp" && name != "k10temp" && name != "zenpower" && name != "cpu_thermal")
    {
      continue;
    }

    if(name == "coretemp")
    {
      std::error_code sensorError;
      for(fs::directory_iterator sensor(path, sensorError); !sensorError && sensor != fs::directory_iterator(); sensor.increment(sensorError))
      {
        const auto file = sensor->path().filename().string();
        const auto suffix = file.find("_label");
        if(suffix != std::string::npos && FirstLine(sensor->path()).find("Package id") == 0)
        {
          inputs.push_back(path / (file.substr(0, suffix) + "_input"));
        }
      }
    }
    else
    {
      inputs.push_back(path / (FirstLine(path / "temp2_label") == "Tdie" ? "temp2_input" : "temp1_input"));
    }
  }
  if(inputs.empty())
  {
    for(fs::directory_iterator zone("/sys/class/thermal", error); !error && zone != fs::directory_iterator(); zone.increment(error))
    {
      const auto type = FirstLine(zone->path() / "type");
      if(type == "x86_pkg_temp" || type == "cpu-thermal" || type == "cpu_thermal")
      {
        inputs.push_back(zone->path() / "temp");
      }
    }
  }
  return inputs;
}

std::optional<float> ReadTemperature(const std::vector<std::filesystem::path>& inputs)
{
  std::optional<float> hottest;
  for(const auto& path : inputs)
  {
    int millidegrees = 0;
    std::ifstream input(path);
    if(input >> millidegrees && millidegrees >= -40000 && millidegrees <= 150000)
    {
      const float degrees = millidegrees / 1000.0f;
      hottest = hottest ? std::max(*hottest, degrees) : degrees;
    }
  }
  return hottest;
}

void ReadMemory(Sample& sample, bool detailed)
{
  std::ifstream input("/proc/meminfo");
  uint64_t available = 0;
  uint64_t swapFree = 0;
  bool hasAvailable = false;
  bool hasSwapFree = false;
  std::string line;
  while(std::getline(input, line))
  {
    const auto separator = line.find(':');
    if(separator == std::string::npos)
    {
      continue;
    }
    const std::string_view name(line.data(), separator);
    std::string_view fields = std::string_view(line).substr(separator + 1);
    uint64_t kibibytes = 0;
    if(name == "MemTotal" && ReadCounter(fields, kibibytes))
    {
      sample.memory.total = kibibytes * 1024;
    }
    else if(name == "MemAvailable" && ReadCounter(fields, kibibytes))
    {
      available = kibibytes * 1024;
      hasAvailable = true;
    }
    else if(detailed && name == "SwapTotal" && ReadCounter(fields, kibibytes))
    {
      sample.swap.total = kibibytes * 1024;
    }
    else if(detailed && name == "SwapFree" && ReadCounter(fields, kibibytes))
    {
      swapFree = kibibytes * 1024;
      hasSwapFree = true;
    }
    if(hasAvailable && sample.memory.total && (!detailed || hasSwapFree))
    {
      break;
    }
  }
  if(hasAvailable && available <= sample.memory.total)
  {
    sample.memory.used = sample.memory.total - available;
  }
  else
  {
    sample.memory = {};
  }
  if(hasSwapFree && swapFree <= sample.swap.total)
  {
    sample.swap.used = sample.swap.total - swapFree;
  }
  else
  {
    sample.swap = {};
  }
}

bool PreferMount(const Volume& left, const Volume& right)
{
  if(left.mount == "/" || right.mount == "/")
  {
    return left.mount == "/" && right.mount != "/";
  }
  if(left.mount.size() != right.mount.size())
  {
    return left.mount.size() < right.mount.size();
  }
  return left.mount < right.mount;
}
} // namespace

SystemStats::SystemStats()
: mMachine(ReadMachine()),
  mTemperatureInputs(FindTemperatureInputs())
{
}

const Machine& SystemStats::GetMachine() const
{
  return mMachine;
}

void SystemStats::ResetRates()
{
  mPreviousCpu.reset();
  mPreviousCores.clear();
  mNextAuxiliarySample = {};
}

std::optional<float> SystemStats::CpuUsage(CpuTimes previous, CpuTimes current)
{
  if(current.total <= previous.total || current.idle < previous.idle)
  {
    return std::nullopt;
  }
  const auto total = current.total - previous.total;
  const auto idle = std::min(total, current.idle - previous.idle);
  return static_cast<float>(total - idle) / total;
}

void SystemStats::ReadCpu(Sample& sample)
{
  mCurrentCores.clear();
  sample.cores.reserve(mPreviousCores.size());
  std::optional<CpuTimes> aggregate;
  std::ifstream stat("/proc/stat");
  std::string line;
  while(std::getline(stat, line) && line.compare(0, 3, "cpu") == 0)
  {
    const auto separator = line.find_first_of(" \t");
    if(separator == std::string::npos)
    {
      continue;
    }
    const std::string_view name(line.data(), separator);
    std::string_view fields = std::string_view(line).substr(separator);
    uint64_t user, nice, system, idle, wait, irq, softirq, steal;
    if(!ReadCounter(fields, user) || !ReadCounter(fields, nice) || !ReadCounter(fields, system) ||
       !ReadCounter(fields, idle) || !ReadCounter(fields, wait) || !ReadCounter(fields, irq) ||
       !ReadCounter(fields, softirq) || !ReadCounter(fields, steal))
    {
      continue;
    }
    const CpuTimes current{user + nice + system + idle + wait + irq + softirq + steal, idle + wait};
    if(name == "cpu")
    {
      aggregate = current;
      if(mPreviousCpu)
      {
        sample.cpu = CpuUsage(*mPreviousCpu, current);
      }
      continue;
    }
    unsigned id = 0;
    const auto end = name.data() + name.size();
    const auto parsed = std::from_chars(name.data() + 3, end, id);
    if(parsed.ec == std::errc() && parsed.ptr == end)
    {
      // /proc/stat lists online CPUs in ID order. Look up by ID so hotplug
      // does not mix the counters when the set of online CPUs changes.
      const auto previous = std::lower_bound(mPreviousCores.begin(), mPreviousCores.end(), id,
        [](const CoreTimes& core, unsigned key) { return core.id < key; });
      const auto usage = previous != mPreviousCores.end() && previous->id == id
        ? CpuUsage(previous->times, current) : std::nullopt;
      sample.cores.push_back({id, usage});
      mCurrentCores.push_back({id, current});
    }
  }
  mPreviousCpu = aggregate;
  mPreviousCores.swap(mCurrentCores);
}

Sample SystemStats::Read(bool detailed)
{
  Sample sample;
  ReadCpu(sample);
  ReadMemory(sample, detailed);
  if(!detailed)
  {
    return sample;
  }

  const auto now = Clock::now();
  if(now >= mNextAuxiliarySample)
  {
    mTemperature = ReadTemperature(mTemperatureInputs);
    mNextAuxiliarySample = now + std::chrono::seconds(5);
  }
  sample.temperature = mTemperature;
  std::array<double, 3> load{};
  if(getloadavg(load.data(), load.size()) == static_cast<int>(load.size()))
  {
    sample.load = load;
  }
  struct sysinfo status{};
  if(sysinfo(&status) == 0 && status.uptime >= 0)
  {
    sample.uptime = static_cast<uint64_t>(status.uptime);
  }

  return sample;
}

namespace
{
bool ReadVolumeSpace(Volume& volume)
{
  struct statvfs stats{};
  if(statvfs(volume.mount.c_str(), &stats) != 0 || stats.f_blocks == 0 || stats.f_bfree > stats.f_blocks)
  {
    return false;
  }

  volume.space.total = uint64_t(stats.f_blocks) * stats.f_frsize;
  volume.space.used = uint64_t(stats.f_blocks - stats.f_bfree) * stats.f_frsize;
  volume.available = uint64_t(std::min(stats.f_bavail, stats.f_bfree)) * stats.f_frsize;
  return true;
}

std::vector<Volume> ReadVolumes()
{
  std::unique_ptr<FILE, decltype(&endmntent)> input(setmntent("/proc/self/mounts", "r"), endmntent);
  std::vector<Volume> volumes;
  if(!input)
  {
    return volumes;
  }

  mntent entry{};
  char buffer[8192];
  while(getmntent_r(input.get(), &entry, buffer, sizeof(buffer)))
  {
    const std::string device = entry.mnt_fsname;
    const std::string type = entry.mnt_type;
    const std::string mount = entry.mnt_dir;
    const bool localDevice = device.compare(0, 5, "/dev/") == 0 && device.compare(0, 9, "/dev/loop") != 0;
    if(mount != "/" && !localDevice && type != "zfs")
    {
      continue;
    }

    auto same = std::find_if(volumes.begin(), volumes.end(), [&device](const Volume& volume) { return volume.device == device; });
    Volume volume{mount, device, type, {}, 0};
    if(same != volumes.end() && !PreferMount(volume, *same))
    {
      continue;
    }

    if(!ReadVolumeSpace(volume))
    {
      continue;
    }
    if(same != volumes.end())
    {
      *same = std::move(volume);
    }
    else
    {
      volumes.push_back(std::move(volume));
    }
  }

  std::sort(volumes.begin(), volumes.end(), PreferMount);
  return volumes;
}
} // namespace

StorageSample SystemStats::ReadStorage(bool detailed)
{
  StorageSample sample;
  if(detailed)
  {
    auto& volumes = sample.volumes.emplace(ReadVolumes());
    const auto root = std::find_if(volumes.begin(), volumes.end(), [](const Volume& volume)
    {
      return volume.mount == "/";
    });
    if(root != volumes.end())
    {
      sample.systemVolume = root->UsableSpace();
    return sample;
    }
  }

  Volume root{"/", {}, {}, {}, 0};
  if(ReadVolumeSpace(root))
  {
    sample.systemVolume = root.UsableSpace();
  }
  return sample;
}
} // namespace Pulse
