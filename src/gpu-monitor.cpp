// SPDX-License-Identifier: Apache-2.0

#include "gpu-monitor.h"

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <dlfcn.h>
#include <fstream>
#include <linux/perf_event.h>
#include <mutex>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace Pulse
{
namespace
{
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr auto DETAILED_INTERVAL = std::chrono::seconds(1);
constexpr auto USAGE_INTERVAL = std::chrono::seconds(2);
constexpr auto TEMPERATURE_INTERVAL = std::chrono::seconds(5);

std::string ReadLine(const fs::path& path)
{
  std::ifstream input(path);
  std::string value;
  std::getline(input, value);
  return value;
}

template<class T>
std::optional<T> ReadValue(const fs::path& path)
{
  std::ifstream input(path);
  T value{};
  return input >> value ? std::optional<T>(value) : std::nullopt;
}

std::vector<fs::path> Children(const fs::path& path)
{
  std::vector<fs::path> result;
  std::error_code error;
  for(fs::directory_iterator item(path, error), end; !error && item != end; item.increment(error))
  {
    result.push_back(item->path());
  }
  std::sort(result.begin(), result.end());
  return result;
}

// The versioned NVML C ABI is loaded only on a machine providing the driver.
// Memory is the v1 structure used by nvmlDeviceGetMemoryInfo.
struct NvmlDevice;
struct NvmlUtilization
{
  unsigned int gpu, memory;
};
struct NvmlMemory
{
  unsigned long long total, free, used;
};

class Nvidia
{
public:
  Nvidia()
  {
    mLibrary = dlopen("libnvidia-ml.so.1", RTLD_LOCAL | RTLD_LAZY);
    if(!mLibrary)
    {
      return;
    }
    const auto init = Symbol<int (*)()>("nvmlInit_v2");
    mShutdown = Symbol<int (*)()>("nvmlShutdown");
    const auto count = Symbol<int (*)(unsigned*)>("nvmlDeviceGetCount_v2");
    const auto handle = Symbol<int (*)(unsigned, NvmlDevice**)>("nvmlDeviceGetHandleByIndex_v2");
    const auto name = Symbol<int (*)(NvmlDevice*, char*, unsigned)>("nvmlDeviceGetName");
    mUtilization = Symbol<decltype(mUtilization)>("nvmlDeviceGetUtilizationRates");
    mMemory = Symbol<decltype(mMemory)>("nvmlDeviceGetMemoryInfo");
    mTemperature = Symbol<decltype(mTemperature)>("nvmlDeviceGetTemperature");
    if(!init || !mShutdown || !count || !handle || init() != 0)
    {
      return;
    }
    mInitialized = true;
    unsigned devices = 0;
    if(count(&devices) != 0)
    {
      return;
    }
    for(unsigned index = 0; index < devices; ++index)
    {
      NvmlDevice* device = nullptr;
      if(handle(index, &device) == 0)
      {
        mDevice = device;
        char buffer[96]{};
        mName = name && name(device, buffer, sizeof(buffer)) == 0 ? buffer : "NVIDIA GPU";
        break;
      }
    }
  }

  ~Nvidia()
  {
    if(mInitialized)
    {
      mShutdown();
    }
    if(mLibrary)
    {
      dlclose(mLibrary);
    }
  }

  explicit operator bool() const
  {
    return mDevice != nullptr;
  }

  GpuSample Read(bool detailed)
  {
    GpuSample sample;
    sample.name = mName;
    NvmlUtilization utilization{};
    if(mUtilization && mUtilization(mDevice, &utilization) == 0 && utilization.gpu <= 100)
    {
      sample.usage = utilization.gpu / 100.0f;
    }
    if(!detailed)
    {
      return sample;
    }
    NvmlMemory memory{};
    if(mMemory && mMemory(mDevice, &memory) == 0 && memory.used <= memory.total)
    {
      sample.memory = {memory.total, memory.used};
    }
    const auto now = Clock::now();
    if(mTemperature && now >= mNextTemperature)
    {
      unsigned int temperature = 0;
      constexpr int gpuSensor = 0; // NVML_TEMPERATURE_GPU
      mLastTemperature = mTemperature(mDevice, gpuSensor, &temperature) == 0
        ? std::optional<float>(temperature) : std::nullopt;
      mNextTemperature = now + TEMPERATURE_INTERVAL;
    }
    sample.temperature = mLastTemperature;
    return sample;
  }

private:
  template<class Function>
  Function Symbol(const char* name)
  {
    return reinterpret_cast<Function>(dlsym(mLibrary, name));
  }

  void* mLibrary{nullptr};
  NvmlDevice* mDevice{nullptr};
  int (*mShutdown)(){nullptr};
  int (*mUtilization)(NvmlDevice*, NvmlUtilization*){nullptr};
  int (*mMemory)(NvmlDevice*, NvmlMemory*){nullptr};
  int (*mTemperature)(NvmlDevice*, int, unsigned int*){nullptr};
  std::string mName;
  std::optional<float> mLastTemperature;
  Clock::time_point mNextTemperature{};
  bool mInitialized{false};
};

class Reader
{
public:
  Reader()
  {
    if(mNvidia)
    {
      return;
    }
    for(const auto& card : Children("/sys/class/drm"))
    {
      const auto name = card.filename().string();
      if(name.compare(0, 4, "card") != 0 || name.size() == 4 || name.find_first_not_of("0123456789", 4) != std::string::npos)
      {
        continue;
      }
      const auto device = card / "device";
      const auto vendor = ReadLine(device / "vendor");
      std::error_code error;
      const auto driver = fs::read_symlink(device / "driver", error).filename().string();
      if(vendor == "0x1002" && driver == "amdgpu")
      {
        mDevice = device;
        mSample.activity = "GPU utilization";
        mSample.name = ReadLine(device / "product_name");
        if(mSample.name.empty())
        {
          mSample.name = "AMD Radeon";
        }
        for(const auto& sensor : Children(device / "hwmon"))
        {
          if(ReadLine(sensor / "name") == "amdgpu")
          {
            mTemperature = sensor / "temp1_input";
            break;
          }
        }
        return;
      }
      if(vendor == "0x8086" && (driver == "i915" || driver == "xe"))
      {
        mSample.name = "Intel graphics";
        mSample.activity = "Render engine";
        if(driver == "i915")
        {
          std::error_code resolveError;
          const auto address = fs::canonical(device, resolveError).filename().string();
          mIntel = OpenIntelCounter(address);
        }
        if(mIntel >= 0)
        {
          return;
        }
      }
    }
  }

  ~Reader()
  {
    if(mIntel >= 0)
    {
      close(mIntel);
    }
  }

  GpuSample Read(bool detailed)
  {
    if(mNvidia)
    {
      return mNvidia.Read(detailed);
    }
    auto sample = mSample;
    if(!mDevice.empty())
    {
      const auto gpu = ReadValue<unsigned>(mDevice / "gpu_busy_percent");
      if(gpu && *gpu <= 100)
      {
        sample.usage = *gpu / 100.0f;
      }
      if(!detailed)
      {
        return sample;
      }
      const auto total = ReadValue<uint64_t>(mDevice / "mem_info_vram_total");
      const auto used = ReadValue<uint64_t>(mDevice / "mem_info_vram_used");
      if(total && used && *used <= *total)
      {
        sample.memory = {*total, *used};
      }
      const auto now = Clock::now();
      if(!mTemperature.empty() && now >= mNextTemperature)
      {
        const auto temp = ReadValue<int>(mTemperature);
        mSample.temperature = temp ? std::optional<float>(*temp / 1000.0f) : std::nullopt;
        mNextTemperature = now + TEMPERATURE_INTERVAL;
      }
      sample.temperature = mSample.temperature;
    }
    else if(mIntel >= 0)
    {
      uint64_t busy = 0;
      const auto now = Clock::now();
      if(read(mIntel, &busy, sizeof(busy)) == sizeof(busy))
      {
        if(mPreviousBusy && busy >= *mPreviousBusy && now > mPreviousTime)
        {
          const auto elapsed = std::chrono::duration<double, std::nano>(now - mPreviousTime).count();
          sample.usage = static_cast<float>(std::clamp((busy - *mPreviousBusy) / elapsed, 0.0, 1.0));
        }
        mPreviousBusy = busy;
        mPreviousTime = now;
      }
      else
      {
        mPreviousBusy.reset();
      }
    }
    return sample;
  }

private:
  static int OpenIntelCounter(std::string address)
  {
    std::replace(address.begin(), address.end(), ':', '_');
    const fs::path sources = "/sys/bus/event_source/devices";
    for(const auto& path : {sources / ("i915_" + address), sources / "i915"})
    {
      auto event = ReadLine(path / "events/rcs0-busy");
      const auto type = ReadValue<unsigned>(path / "type");
      constexpr char prefix[] = "config=";
      if(!type || event.compare(0, sizeof(prefix) - 1, prefix) != 0)
      {
        continue;
      }
      const char* begin = event.c_str() + sizeof(prefix) - 1;
      char* end = nullptr;
      const auto config = std::strtoull(begin, &end, 0);
      if(end == begin || *end != '\0')
      {
        continue;
      }
      perf_event_attr attr{};
      attr.size = sizeof(attr);
      attr.type = *type;
      attr.config = config;
      const auto cpu = ReadValue<int>(path / "cpumask").value_or(0);
      const auto fd = syscall(SYS_perf_event_open, &attr, -1, cpu, -1, PERF_FLAG_FD_CLOEXEC);
      if(fd >= 0)
      {
        return static_cast<int>(fd);
      }
    }
    return -1;
  }

  Nvidia mNvidia;
  GpuSample mSample;
  fs::path mDevice, mTemperature;
  int mIntel{-1};
  std::optional<uint64_t> mPreviousBusy;
  Clock::time_point mPreviousTime{}, mNextTemperature{};
};
} // namespace

struct GpuMonitor::Impl
{
  void Run()
  {
    std::unique_lock lock(mutex);
    while(!stopping)
    {
      changed.wait(lock, [this] { return mode != Mode::Stopped || stopping; });
      if(stopping)
      {
        break;
      }
      const auto session = generation;
      const bool detailed = mode == Mode::Detailed;
      const auto interval = detailed ? DETAILED_INTERVAL : USAGE_INTERVAL;
      lock.unlock();
      {
        Reader reader;
        lock.lock();
        const auto interrupted = [&] { return stopping || generation != session; };
        while(!interrupted())
        {
          const auto next = Clock::now() + interval;
          lock.unlock();
          auto sample = reader.Read(detailed);
          lock.lock();
          if(!interrupted())
          {
            pending = std::move(sample);
            changed.wait_until(lock, next, interrupted);
          }
        }
        lock.unlock();
      }
      lock.lock();
    }
  }

  std::mutex mutex;
  std::condition_variable changed;
  std::thread worker;
  std::optional<GpuSample> pending;
  Mode mode{Mode::Stopped};
  unsigned generation{0};
  bool stopping{false};
};

GpuMonitor::GpuMonitor()
: mImpl(std::make_unique<Impl>())
{
}

GpuMonitor::~GpuMonitor()
{
  {
    std::lock_guard lock(mImpl->mutex);
    mImpl->stopping = true;
  }
  mImpl->changed.notify_one();
  if(mImpl->worker.joinable())
  {
    mImpl->worker.join();
  }
}

void GpuMonitor::SetMode(Mode mode)
{
  {
    std::lock_guard lock(mImpl->mutex);
    if(mImpl->mode == mode)
    {
      return;
    }
    mImpl->mode = mode;
    mImpl->pending.reset();
    ++mImpl->generation;
    if(mode != Mode::Stopped && !mImpl->worker.joinable())
    {
      mImpl->worker = std::thread([impl = mImpl.get()] { impl->Run(); });
    }
  }
  mImpl->changed.notify_one();
}

std::optional<GpuSample> GpuMonitor::TakeSample()
{
  std::lock_guard lock(mImpl->mutex);
  return std::exchange(mImpl->pending, std::nullopt);
}
} // namespace Pulse
